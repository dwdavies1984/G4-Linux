/* SPDX-License-Identifier: GPL-2.0-or-later */
/* saver.c: running the screen saver (the interface is in SAVERS.md).
 *
 * The chosen saver (saver=NAME in ~/.config/g4linux/lock) is SAVERS/NAME, run with
 * the window to draw in: "--window 0xID" and G4_SAVER_WINDOW=0xID. That window is
 * the locker's: black, inside the cover, under the lock screen's own. A saver can
 * never touch the lock:
 *
 *   it runs at the lowest priority there is (SCHED_IDLE, nice 19), in a process
 *   group of its own, first in line if memory runs out;
 *   the moment someone is back it is frozen (SIGSTOP), its window goes, and it is
 *   told to stop; a second later it is killed;
 *   if it crashes it is started again, three times a minute at most; after that, or
 *   if it uses the whole processor for a minute or more than 256 MB, it is killed
 *   and the screen stays black;
 *   if the locker itself is held up for 8 seconds (a saver that grabbed the X
 *   server, say), a watchdog kills the saver.
 *
 * On battery the screen just goes black (saver-on-battery=yes runs it anyway). A saver
 * whose description says OpenGL=yes isn't run where there's no 3D, nor one that isn't
 * installed: drift (the wallpaper, drifting) runs instead. */
#define _GNU_SOURCE
#include "lock.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_RSS (256L << 20)

static Window win;                      /* the saver's window, while there is one */
static volatile pid_t pid;              /* the saver, while it runs */
static volatile pid_t dying;            /* one told to stop: killed if it hasn't in a second */
static double kill_at, restart_at, next_check, last_t;
static unsigned long long last_cpu;
static int starts, hot;
static double starts_since;
static bool banned;                     /* misbehaved: black until the next screen saver */

pid_t spawn(const char *prog, char *const argv[], int in, int out, bool lowly, char **env)
{
	pid_t parent = getpid();
	pid_t p = fork();
	if (p != 0)
		return p;
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	if (getppid() != parent)
		_exit(127);
	if ((in >= 0 && dup2(in, 0) < 0) || (out >= 0 && dup2(out, 1) < 0))
		_exit(127);
	if (lowly) {
		/* Only the time nothing else wants: never the locker's. */
		setpgid(0, 0);
		struct sched_param sp = {0};
		sched_setscheduler(0, SCHED_IDLE, &sp);
		setpriority(PRIO_PROCESS, 0, 19);
		int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
		if (fd >= 0) {
			if (write(fd, "1000", 4) < 0) {}
			close(fd);
		}
	}
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	signal(SIGPIPE, SIG_DFL);
	if (env)
		execve(prog, argv, env);
	else
		execv(prog, argv);
	_exit(127);
}

static bool file_says(const char *path, const char *key, char *out, size_t room)
{
	FILE *f = fopen(path, "re");
	if (!f)
		return false;
	char line[256];
	size_t k = strlen(key);
	bool found = false;
	while (!found && fgets(line, sizeof line, f)) {
		char *p = line;
		while (*p == ' ' || *p == '\t') p++;
		if (strncmp(p, key, k))
			continue;
		p += k;
		while (*p == ' ' || *p == '\t') p++;
		if (*p != '=' && *p != ':')
			continue;
		p++;
		while (*p == ' ' || *p == '\t') p++;
		p[strcspn(p, "\r\n")] = 0;
		snprintf(out, room, "%s", p);
		found = true;
	}
	fclose(f);
	return found;
}

/* On battery? g4-power's note, else the PMU's own word. */
static bool on_battery(void)
{
	char v[32];
	if (file_says("/run/g4linux/power", "source", v, sizeof v))
		return !strcmp(v, "battery");
	if (file_says("/proc/pmu/info", "AC Power", v, sizeof v))
		return atoi(v) == 0;
	return false;
}

/* Is there 3D here? A graphics driver, and neither a basic session (Shift at the
 * login screen) nor a graphics mode without it. */
static bool have_opengl(void)
{
	if (access("/dev/dri/card0", F_OK) && access("/dev/dri/card1", F_OK))
		return false;
	char note[128];
	const char *user = getenv("USER");
	if (user && !strchr(user, '/')) {
		snprintf(note, sizeof note, "/run/g4linux/basic-session-%s", user);
		if (!access(note, F_OK))
			return false;
	}
	char cmd[4096] = "";
	FILE *f = fopen("/proc/cmdline", "re");
	if (f) {
		if (!fgets(cmd, sizeof cmd, f))
			cmd[0] = 0;
		fclose(f);
	}
	return !strstr(cmd, "g4linux.graphics=safe") && !strstr(cmd, "g4linux.graphics=basic") &&
	       !strstr(cmd, "g4linux.graphics=soft");
}

static bool valid_name(const char *n)
{
	if (!*n || strlen(n) > 30)
		return false;
	for (const char *c = n; *c; c++)
		if (!islower((unsigned char)*c) && !isdigit((unsigned char)*c) && *c != '-' && *c != '_')
			return false;
	return true;
}

/* Drift (the wallpaper, drifting) needs no 3D and comes with the lock screen: what
 * runs when the chosen saver can't. NULL (black) if even drift isn't there. */
static const char *instead(char *path, size_t room, const char *why)
{
	snprintf(path, room, "%s/drift", SAVERS);
	if (strcmp(settings.saver, "drift") && !access(path, X_OK)) {
		say("%s: drift instead", why);
		return "drift";
	}
	say("%s: black instead", why);
	return NULL;
}

/* The saver to run, or NULL for black. */
static const char *choose(char *path, size_t room)
{
	const char *n = settings.saver;
	if (!strcmp(n, "blank"))
		return NULL;
	if (!valid_name(n)) {
		say("no saver can be called \"%s\": black instead", n);
		return NULL;
	}
	if (!settings.saver_on_battery && on_battery())
		return NULL;
	char why[400];
	snprintf(path, room, "%s/%s", SAVERS, n);
	if (access(path, X_OK)) {
		snprintf(why, sizeof why, "there's no saver %s", path);
		return instead(path, room, why);
	}
	char about[300], gl[16];
	snprintf(about, sizeof about, "%s/%s.saver", SAVERS, n);
	if (file_says(about, "OpenGL", gl, sizeof gl) && !strcasecmp(gl, "yes") && !have_opengl()) {
		snprintf(why, sizeof why, "the %s saver needs 3D, which this session hasn't", n);
		return instead(path, room, why);
	}
	return n;
}

/* Its own settings, "NAME.SETTING=value" in the lock file, as G4_SAVER_SETTING:
 * added to env (which has room for 32 more). */
static void saver_environment(const char *name, char **env, int *n)
{
	FILE *f = fopen(settings_file(), "re");
	if (!f)
		return;
	char line[256];
	size_t k = strlen(name);
	for (int added = 0; added < 32 && fgets(line, sizeof line, f);) {
		if (strncmp(line, name, k) || line[k] != '.')
			continue;
		char *key = line + k + 1, *eq = strchr(key, '=');
		if (!eq)
			continue;
		*eq = 0;
		char *v = eq + 1;
		v[strcspn(v, "\r\n")] = 0;
		while (*v == ' ') v++;
		char var[64] = "G4_SAVER_";
		size_t m = strlen(var);
		bool ok = true;
		for (char *c = key; *c && *c != ' ' && ok; c++) {
			if (m >= sizeof var - 1 || !(isalnum((unsigned char)*c) || *c == '-' || *c == '_'))
				ok = false;
			else
				var[m++] = *c == '-' ? '_' : toupper((unsigned char)*c);
		}
		var[m] = 0;
		if (!ok || m <= 9 || !strcmp(var, "G4_SAVER_WINDOW"))
			continue;
		if (asprintf(&env[*n], "%s=%s", var, v) > 0) {
			(*n)++;
			added++;
		}
	}
	fclose(f);
}

static void run(void)
{
	char path[300];
	const char *name = choose(path, sizeof path);
	if (!name || !win || banned)
		return;
	char hex[32];
	snprintf(hex, sizeof hex, "0x%lx", win);
	XSync(dpy, False);              /* (the window must exist before the saver looks for it) */
	/* Our environment (DISPLAY and the rest), the window, and its own settings. */
	extern char **environ;
	int count = 0, n = 0;
	while (environ[count])
		count++;
	char **env = calloc(count + 34, sizeof *env);
	if (!env)
		return;
	for (int i = 0; i < count; i++)
		if (strncmp(environ[i], "G4_SAVER_", 9))
			env[n++] = environ[i];
	int ours = n;
	if (asprintf(&env[n], "G4_SAVER_WINDOW=%s", hex) > 0)
		n++;
	saver_environment(name, env, &n);
	int null = open("/dev/null", O_RDONLY | O_CLOEXEC);
	char *argv[] = {(char *)name, "--window", hex, NULL};
	pid_t p = spawn(path, argv, null, -1, true, env);
	if (null >= 0)
		close(null);
	for (int i = ours; i < n; i++)
		free(env[i]);
	free(env);
	if (p < 0)
		return;
	setpgid(p, p);                  /* (both sides, so a kill of the group can't miss) */
	pid = p;
	last_cpu = 0;
	last_t = now();
	next_check = last_t + 5;
	hot = 0;
}

void saver_start(Window cover, int w, int h)
{
	if (win || !cover)
		return;
	XSetWindowAttributes a = {.background_pixel = BlackPixel(dpy, DefaultScreen(dpy)), .backing_store = NotUseful};
	win = XCreateWindow(dpy, cover, 0, 0, w, h, 0, CopyFromParent, InputOutput, CopyFromParent,
			    CWBackPixel | CWBackingStore, &a);
	XMapRaised(dpy, win);
	starts = 0;
	starts_since = now();
	banned = false;
	restart_at = 0;
	run();
}

static void end_dying(void)
{
	if (dying > 0)
		kill(-dying, SIGKILL);
}

void saver_stop(void)
{
	if (pid > 0) {
		end_dying();
		/* Frozen at once, so it draws nothing more and costs nothing; then asked to
		 * finish, and killed outright if it hasn't in a second. */
		kill(-pid, SIGSTOP);
		kill(-pid, SIGTERM);
		kill(-pid, SIGCONT);
		dying = pid;
		kill_at = now() + 1;
		pid = 0;
	}
	if (win) {
		XDestroyWindow(dpy, win);
		win = None;
	}
	restart_at = 0;
}

void saver_kill_now(void)
{
	/* (From a signal handler: kill() only.) */
	if (pid > 0)
		kill(-pid, SIGKILL);
	if (dying > 0)
		kill(-dying, SIGKILL);
}

void saver_resize(int w, int h)
{
	if (win)
		XResizeWindow(dpy, win, w, h);
}

bool saver_child_exited(pid_t p, int status)
{
	if (p == dying && p > 0) {
		kill(-p, SIGKILL);      /* (anything it started, too) */
		dying = 0;
		return true;
	}
	if (p != pid || p <= 0)
		return false;
	kill(-p, SIGKILL);
	pid = 0;
	if (win)
		XClearWindow(dpy, win);         /* black */
	if (banned || (WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 3 || WEXITSTATUS(status) == 127))) {
		if (WIFEXITED(status) && WEXITSTATUS(status))
			say("the %s saver can't run here (status %d): black instead", settings.saver, WEXITSTATUS(status));
		return true;
	}
	double t = now();
	if (t - starts_since > 60) {
		starts = 0;
		starts_since = t;
	}
	if (++starts <= 3) {
		say("the %s saver stopped (%s %d): starting it again", settings.saver,
		    WIFSIGNALED(status) ? "signal" : "status", WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
		restart_at = t + .5 * (1 << (starts - 1));
	} else {
		say("the %s saver keeps stopping: black instead", settings.saver);
	}
	return true;
}

/* How much processor and memory it has used: killed if it eats the Mac. */
static void watch(double t)
{
	char path[64], buf[1024];
	snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = 0;
	/* After the name in brackets: state, then 10 more, then utime and stime; rss is 24th. */
	char *p = strrchr(buf, ')');
	unsigned long long ut = 0, st = 0;
	long rss = 0;
	if (!p || sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %*d %*d %*u %*u %ld",
			 &ut, &st, &rss) != 3)
		return;
	unsigned long long cpu = ut + st;
	double secs = t - last_t;
	if (last_cpu && secs > 0) {
		double share = (cpu - last_cpu) / (double)sysconf(_SC_CLK_TCK) / secs;
		hot = share > .95 ? hot + (int)(secs + .5) : 0;
	}
	if (getenv("G4_LOCK_DEBUG"))
		say("saver %d: cpu %llu (was %llu) over %.1f s, hot %d, rss %ld pages", (int)pid, cpu, last_cpu, secs, hot, rss);
	last_cpu = cpu;
	last_t = t;
	const char *why = NULL;
	if (hot >= 60)
		why = "used the whole processor for a minute";
	else if (rss * sysconf(_SC_PAGESIZE) > MAX_RSS)
		why = "used more than 256 MB";
	if (why) {
		say("the %s saver %s: stopped, black instead", settings.saver, why);
		banned = true;
		kill(-pid, SIGKILL);
	}
}

static void at(double *next, double t)
{
	if (t < *next)
		*next = t;
}

void saver_timers(double t, double *next)
{
	if (dying > 0) {
		if (t >= kill_at) {
			end_dying();
			kill_at = t + 1;
		}
		at(next, kill_at);
	}
	if (restart_at && !pid) {
		if (t >= restart_at) {
			restart_at = 0;
			run();
		} else {
			at(next, restart_at);
		}
	}
	if (pid > 0) {
		if (t >= next_check) {
			watch(t);
			next_check = t + 5;
		}
		at(next, next_check);
	}
}
