/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-dm: G4 Linux's display manager, new in G4 Linux 27 in place of WDM.
 *
 *   g4-dm [-n] [-c FILE]
 *
 * -n stays in the foreground and also logs to standard error (for testing); without
 * it, it goes into the background and writes /run/g4-dm.pid, as Gentoo's
 * display-manager service expects (DISPLAYMANAGER="g4-dm" in /etc/conf.d/display-manager).
 * -c reads settings from FILE instead of /etc/g4linux/login.conf. Its log is
 * /var/log/g4-dm.log.
 *
 * Round and round, until OpenRC stops it (SIGTERM):
 *
 *   1. A fresh X server on vt7 (Xorg's -auth with a new random cookie, -nolisten tcp,
 *      -background none, -noreset), and a wait for it to say it's ready (SIGUSR1).
 *   2. The login window, g4-login, as its own unprivileged account (g4-greeter), with
 *      a copy of the cookie in a folder made afresh each time (so nothing it writes
 *      survives it). It sends the name and password over a socket (greeter.c).
 *   3. A worker checks them with PAM (session.c). A wrong password: g4-login shakes
 *      its head (SIGUSR1). Refused for another reason (too many tries, logins off,
 *      an expired password): a byte on the socket says which, then SIGUSR2. Right:
 *      the login window stops (every process of its account), the X server is given
 *      a new cookie and reset (SIGHUP), which closes every connection and forgets the
 *      old cookie, so nothing the login window ever had can reach the session's screen.
 *   4. The worker runs the session, and ends everything of it at logout.
 *   5. The X server is stopped: the next login gets a new one, with nothing of the
 *      last session left in it. So does a login window that stopped by itself.
 *
 * Restart and Shut Down come only from the login window, never from a session (which
 * has no way to talk to g4-dm). If X or the login window stops five times running,
 * each within half a minute, g4-dm gives up: a plain message on the first console,
 * where the person can log in as usual, and never a shell. If g4-dm itself is killed,
 * the X server and the login window go with it (and so the session: its programs lose
 * their screen), so that OpenRC can start it afresh. (The kernel's parent-death signal
 * doesn't always reach X: a security module's profile for X, or a set-user-ID X,
 * clears it. So a g4-dm that finds an X server of an earlier one still running stops
 * it first.) */
#define _GNU_SOURCE
#include "dm.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/vt.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define X_START_SECONDS 60       /* a G4 with a slow disk can take a while */
#define X_START_MAX_SECONDS 300  /* ...and longer while it is still working (cold caches, a slow G4) */
#define X_PROGRESS_SECONDS 15    /* past X_START_SECONDS, how often it must have done some work */
#define X_RESET_SECONDS 30
#define CHECK_SECONDS 120        /* the longest a password check may take */
#define FAST_SECONDS 30          /* a failure sooner than this after starting is a quick one */
#define GIVE_UP_AFTER 5          /* quick failures in a row */

typedef struct {
	pid_t pid;                   /* 0: not running */
	double started;
	int status;                  /* how it ended, once it has */
	const char *what;            /* for the log */
} Child;

typedef struct {
	int sock;                    /* to the worker */
	uid_t uid;
	gid_t gid;
	char name[NAME_MAX_LEN];
	char why;                    /* refused: a WHY_ reason (dm.h), or 0 */
} Login;

static Child xsrv = {.what = "the X server"}, greeter = {.what = "the login window"},
	worker = {.what = "the session's worker"};
static int sigfd = -1;
static bool stopping, hurry, foreground;
static int x_ready;                       /* SIGUSR1s from this X server */
static unsigned char cookie[COOKIE_LEN];  /* the X server's cookie now */
static int greeter_fd = -1;
static unsigned char gbuf[1024];          /* what the login window has sent */
static size_t glen;
static Request req;                       /* (gbuf and req are locked in memory) */
static uid_t greeter_uid;
static gid_t greeter_gid;

/* ---- Waiting ---- */

static void ended_how(char *out, size_t size, int st)
{
	if (WIFEXITED(st))
		snprintf(out, size, "exit status %d", WEXITSTATUS(st));
	else if (WIFSIGNALED(st))
		snprintf(out, size, "signal %d, %s", WTERMSIG(st), strsignal(WTERMSIG(st)));
	else
		snprintf(out, size, "status %d", st);
}

/* Collect children that have ended. Ones that aren't X, the login window or the
 * worker were left behind by them (g4-dm is their subreaper): nothing to do. */
static void collect(void)
{
	int st;
	pid_t p;
	while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
		Child *c = p == xsrv.pid ? &xsrv : p == greeter.pid ? &greeter : p == worker.pid ? &worker : NULL;
		if (c) {
			c->pid = 0;
			c->status = st;
		}
	}
}

static void handle_signals(void)
{
	struct signalfd_siginfo si;
	while (read(sigfd, &si, sizeof si) == (ssize_t)sizeof si) {
		switch (si.ssi_signo) {
		case SIGUSR1:
			if (xsrv.pid && (pid_t)si.ssi_pid == xsrv.pid)
				x_ready++;
			break;
		case SIGTERM:
		case SIGINT:
			if (stopping) {
				hurry = true;
				say("asked again to stop: hurrying");
			} else {
				say("asked to stop");
			}
			stopping = true;
			break;
		default:
			break;
		}
	}
	collect();
}

/* Wait until fd has something to read (1), or a signal comes or ms pass (0).
 * fd -1: none; ms -1: no limit. */
static int wait_event(int fd, int ms)
{
	struct pollfd p[2] = {{sigfd, POLLIN, 0}, {fd, POLLIN, 0}};
	int r = poll(p, fd >= 0 ? 2 : 1, ms);
	handle_signals();
	return r > 0 && fd >= 0 && (p[1].revents & (POLLIN | POLLHUP | POLLERR));
}

/* How much work a process has done: its CPU time in clock ticks and its major page faults
 * (pages read from disk), from /proc; -1 if it's gone. */
static long long cpu_ticks(pid_t pid)
{
	char path[64], buf[1024];
	snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = 0;
	char *p = strrchr(buf, ')');      /* the name may hold spaces: count fields after it */
	if (!p)
		return -1;
	unsigned long long maj = 0, ut = 0, st = 0;
	/* after ")": state(3) ppid pgrp session tty tpgid flags minflt cminflt majflt(12) cmajflt utime(14) stime(15) */
	if (sscanf(p + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %llu %*u %llu %llu", &maj, &ut, &st) != 3)
		return -1;
	return (long long)(ut + st + maj);   /* CPU time, and pages read from disk: work either way */
}

static int ms_until(double t)
{
	double left = t - now();
	return left <= 0 ? 0 : (int)(left * 1000) + 1;
}

static void pause_for(int ms)
{
	double until = now() + ms / 1000.0;
	while (!stopping && now() < until)
		wait_event(-1, ms_until(until));
}

/* SIGTERM, ms to go, then SIGKILL. */
static void end_child(Child *c, int ms)
{
	if (!c->pid)
		return;
	kill(c->pid, SIGTERM);
	double until = now() + ms / 1000.0;
	while (c->pid && now() < until)
		wait_event(-1, ms_until(until));
	if (!c->pid)
		return;
	say("%s didn't stop when asked: killing it", c->what);
	kill(c->pid, SIGKILL);
	until = now() + 5;
	while (c->pid && now() < until)
		wait_event(-1, ms_until(until));
	if (c->pid) {
		say("%s (%d) couldn't be stopped", c->what, (int)c->pid);
		c->pid = 0;
	}
}

/* In a new child: standard input from /dev/null, output to the log. */
static void stdio_to_log(void)
{
	int null = open("/dev/null", O_RDONLY);
	if (null >= 0 && null != 0) {
		dup2(null, 0);
		close(null);
	}
	dup2(log_fd(), 1);
	dup2(log_fd(), 2);
}

/* In a new child (after any change of user, which clears it): SIGTERM when g4-dm
 * goes, however it goes. */
static void end_with_us(pid_t us)
{
	prctl(PR_SET_PDEATHSIG, SIGTERM);
	if (getppid() != us)
		_exit(1);                  /* it had gone already */
}

/* ---- The X server ---- */

static bool server_auth(void)
{
	unsigned char entry[128];
	if (!random_bytes(cookie, COOKIE_LEN)) {
		say("no random numbers for a cookie");
		return false;
	}
	size_t len = xauth_entry(entry, sizeof entry, conf.display, cookie);
	bool ok = len && write_file(SERVER_AUTH, entry, len, 0600, 0, 0);
	explicit_bzero(entry, sizeof entry);
	if (!ok)
		say("can't write %s: %s", SERVER_AUTH, strerror(errno));
	return ok;
}

static void x_stop(void)
{
	end_child(&xsrv, hurry ? 2000 : 5000);
	unlink(SERVER_AUTH);
	unlink(SERVER_PID);
	explicit_bzero(cookie, sizeof cookie);
}

/* An X server an earlier g4-dm left running (it was killed, and X wasn't told): known
 * by the PID it noted and by its command line (our -auth), so that nothing else is
 * ever stopped by mistake. Stopped (SIGTERM, then SIGKILL), and waited for. */
static void x_leftover(void)
{
	char text[32] = "", path[64], cmd[4096];
	int fd = open(SERVER_PID, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return;
	ssize_t n = read(fd, text, sizeof text - 1);
	close(fd);
	unlink(SERVER_PID);
	long pid = n > 0 ? strtol(text, NULL, 10) : 0;
	if (pid <= 1)
		return;
	snprintf(path, sizeof path, "/proc/%ld/cmdline", pid);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	n = read(fd, cmd, sizeof cmd - 1);
	close(fd);
	if (n <= 0)
		return;
	cmd[n] = 0;
	bool ours = false;
	for (ssize_t i = 0; i < n; i++) {        /* each argument: "-auth", then SERVER_AUTH */
		if (!strcmp(cmd + i, "-auth") && i + 6 < n && !strcmp(cmd + i + 6, SERVER_AUTH))
			ours = true;
		i += strlen(cmd + i);
	}
	if (!ours)
		return;
	say("the X server of an earlier g4-dm (%ld) is still running: stopping it", pid);
	kill(pid, SIGTERM);
	for (int i = 0; i < 100 && kill(pid, 0) == 0; i++)
		nap(50);
	if (kill(pid, 0) == 0) {
		kill(pid, SIGKILL);
		for (int i = 0; i < 40 && kill(pid, 0) == 0; i++)
			nap(50);
	}
}

/* Wait for the X server's next "ready" (a SIGUSR1 more than BEFORE): LIMIT seconds; past
 * that, on while the server is still working (it used the CPU in the last
 * X_PROGRESS_SECONDS), up to X_START_MAX_SECONDS. A server stuck in a driver uses none and
 * is given up on at LIMIT, as before; one that is slow from cold caches, on a slow G4 or
 * under emulation (xkbcomp compiling the keymap alone took 45 s there), is waited for, at
 * its start and at the reset for a login alike. WHAT says which, once, in the log. */
static void x_wait(int before, int limit, const char *what)
{
	double start = now(), until = start + limit - X_PROGRESS_SECONDS;
	double hard = start + X_START_MAX_SECONDS;
	/* (a first look X_PROGRESS_SECONDS before the limit, to compare the next with) */
	while (x_ready == before && xsrv.pid && !stopping && now() < until)
		wait_event(-1, ms_until(until));
	long long ticks = xsrv.pid ? cpu_ticks(xsrv.pid) : -1;
	until = start + limit;
	bool said = false;
	for (;;) {
		while (x_ready == before && xsrv.pid && !stopping && now() < until)
			wait_event(-1, ms_until(until));
		if (x_ready != before || !xsrv.pid || stopping || now() >= hard)
			break;
		long long t = cpu_ticks(xsrv.pid);
		if (t < 0 || ticks < 0 || t == ticks)
			break;                     /* gone, or no work since the last look: stuck */
		if (!said) {
			say("the X server %s after %d seconds but is still working: waiting", what, limit);
			said = true;
		}
		ticks = t;
		until = now() + X_PROGRESS_SECONDS;
		if (until > hard)
			until = hard;
	}
}

static bool x_start(void)
{
	log_rotate_if_big();
	if (!server_auth())
		return false;
	char *argv[48], vt[16], opts[sizeof conf.x_options];
	int n = 0;
	argv[n++] = conf.x_server;
	argv[n++] = conf.display;
	if (conf.vt > 0) {
		snprintf(vt, sizeof vt, "vt%d", conf.vt);
		argv[n++] = vt;
	}
	argv[n++] = "-auth";
	argv[n++] = SERVER_AUTH;
	argv[n++] = "-nolisten";
	argv[n++] = "tcp";
	argv[n++] = "-background";
	argv[n++] = "none";
	argv[n++] = "-noreset";            /* only g4-dm resets it (SIGHUP), at login */
	snprintf(opts, sizeof opts, "%s", conf.x_options);
	char *save = NULL;
	for (char *w = strtok_r(opts, " \t", &save); w && n < 46; w = strtok_r(NULL, " \t", &save))
		argv[n++] = w;
	argv[n] = NULL;

	x_ready = 0;
	pid_t us = getpid(), pid = fork();
	if (pid == 0) {
		child_defaults();
		end_with_us(us);
		signal(SIGUSR1, SIG_IGN);      /* so the X server tells us when it's ready */
		stdio_to_log();
		closefrom(3);
		char *env[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/", NULL};
		execve(argv[0], argv, env);
		dprintf(2, "g4-dm: can't start %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	if (pid < 0) {
		say("can't start the X server: %s", strerror(errno));
		return false;
	}
	xsrv.pid = pid;
	xsrv.started = now();
	char text[32];
	int len = snprintf(text, sizeof text, "%d\n", (int)pid);
	if (!write_file(SERVER_PID, text, len, 0600, 0, 0))
		say("can't write %s: %s", SERVER_PID, strerror(errno));
	double start = now();
	x_wait(0, X_START_SECONDS, "isn't ready");
	if (x_ready) {
		say("the X server is ready (%s on %s)", conf.x_server, conf.display);
		return true;
	}
	if (!xsrv.pid) {
		char how[80];
		ended_how(how, sizeof how, xsrv.status);
		say("the X server stopped as it started (%s): see its log, /var/log/Xorg.0.log", how);
	} else if (!stopping) {
		say("the X server wasn't ready after %d seconds", (int)(now() - start + 0.5));
	}
	x_stop();
	return false;
}

/* A new cookie, then a reset: every connection closes, and only the new cookie opens
 * a new one. */
static bool x_reset(void)
{
	if (!xsrv.pid || !server_auth())
		return false;
	int before = x_ready;
	kill(xsrv.pid, SIGHUP);
	x_wait(before, X_RESET_SECONDS, "isn't back from its reset");
	if (x_ready > before)
		return true;
	say("the X server didn't come back from its reset");
	return false;
}

/* ---- The login window ---- */

static bool greeter_account(void)
{
	struct passwd *pw = getpwnam(conf.greeter_user);
	if (!pw || pw->pw_uid == 0 || pw->pw_gid == 0) {
		say("there's no account %s for the login window (g4linux/dm needs acct-user/g4-greeter); "
		    "it won't run as root", conf.greeter_user);
		return false;
	}
	greeter_uid = pw->pw_uid;
	greeter_gid = pw->pw_gid;
	return true;
}

/* Nothing of the login window's left: its processes, then its folder (emptied as
 * its account, then removed by root). */
static void greeter_cleanup(void)
{
	if (!greeter_uid)
		return;
	kill_all_of(greeter_uid, greeter_gid);
	struct stat st;
	if (lstat(GREETER_DIR, &st) != 0)
		return;
	if (S_ISDIR(st.st_mode) && st.st_uid == greeter_uid)
		empty_dir_as(GREETER_DIR, greeter_uid, greeter_gid);
	if (rmdir(GREETER_DIR) != 0) {
		char aside[80];
		snprintf(aside, sizeof aside, "%s.old-%ld", GREETER_DIR, (long)time(NULL));
		if (rename(GREETER_DIR, aside) == 0)
			say("the login window's folder couldn't be emptied: moved to %s", aside);
		else
			say("the login window's folder couldn't be emptied or moved: %s", strerror(errno));
	}
}

static void greeter_stop(void)
{
	if (greeter_fd >= 0) {
		close(greeter_fd);
		greeter_fd = -1;
	}
	end_child(&greeter, hurry ? 1000 : 3000);
	explicit_bzero(gbuf, sizeof gbuf);
	glen = 0;
	greeter_cleanup();
}

static bool greeter_start(void)
{
	if (!greeter_account())
		return false;
	greeter_cleanup();
	if (mkdir(GREETER_DIR, 0700) != 0) {
		say("can't make %s: %s", GREETER_DIR, strerror(errno));
		return false;
	}
	/* Its cookie, written while the folder is still root's alone. */
	unsigned char entry[128];
	size_t len = xauth_entry(entry, sizeof entry, conf.display, cookie);
	bool ok = len && write_file(GREETER_DIR "/Xauthority", entry, len, 0400, greeter_uid, greeter_gid);
	explicit_bzero(entry, sizeof entry);
	if (!ok || chown(GREETER_DIR, greeter_uid, greeter_gid) != 0) {
		say("can't set up %s: %s", GREETER_DIR, strerror(errno));
		return false;
	}

	char **env = NULL;
	size_t n = 0;
	env_set(&env, &n, "DISPLAY", conf.display);
	env_set(&env, &n, "XAUTHORITY", GREETER_DIR "/Xauthority");
	env_set(&env, &n, "HOME", GREETER_DIR);
	env_set(&env, &n, "XDG_RUNTIME_DIR", GREETER_DIR);
	env_set(&env, &n, "USER", conf.greeter_user);
	env_set(&env, &n, "LOGNAME", conf.greeter_user);
	env_set(&env, &n, "SHELL", "/bin/sh");
	env_set(&env, &n, "PATH", "/usr/bin:/bin");
	if (conf.cursor_theme[0])
		env_set(&env, &n, "XCURSOR_THEME", conf.cursor_theme);
	/* No daemons for it: no session bus, no dconf, no GVfs, no accessibility bus. */
	env_set(&env, &n, "DBUS_SESSION_BUS_ADDRESS", "disabled:");
	env_set(&env, &n, "GSETTINGS_BACKEND", "memory");
	env_set(&env, &n, "GIO_USE_VFS", "local");
	env_set(&env, &n, "NO_AT_BRIDGE", "1");
	locale_from_files(&env, &n);

	/* A socket rather than WDM's pipe, so that g4-dm can say why a login was refused. */
	int p[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, p) != 0) {
		say("can't make a socket: %s", strerror(errno));
		return false;
	}
	pid_t us = getpid(), pid = fork();
	if (pid == 0) {
		child_defaults();
		setsid();
		stdio_to_log();
		int w = fcntl(p[1], F_DUPFD, 10);    /* out of the way, then onto 3 (not close-on-exec) */
		if (w < 0 || dup2(w, 3) != 3)
			_exit(126);
		closefrom(4);
		/* It can't fill the disk through the log, nor become anyone else. */
		struct rlimit fsize = {4 << 20, 4 << 20};
		setrlimit(RLIMIT_FSIZE, &fsize);
		signal(SIGXFSZ, SIG_IGN);
		if (setgroups(0, NULL) != 0 || setgid(greeter_gid) != 0 || setuid(greeter_uid) != 0 ||
		    getuid() != greeter_uid || geteuid() != greeter_uid || getegid() != greeter_gid ||
		    setuid(0) == 0) {
			dprintf(2, "g4-dm: the login window couldn't become %s\n", conf.greeter_user);
			_exit(126);
		}
		prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
		end_with_us(us);
		if (chdir(GREETER_DIR) != 0 && chdir("/") != 0)
			_exit(126);
		char *argv[] = {"g4-login", "-f3", "--g4-dm", NULL};
		execve(conf.greeter, argv, env);
		dprintf(2, "g4-dm: can't start %s: %s\n", conf.greeter, strerror(errno));
		_exit(127);
	}
	close(p[1]);
	for (size_t i = 0; i < n; i++)
		free(env[i]);
	free(env);
	if (pid < 0) {
		close(p[0]);
		say("can't start the login window: %s", strerror(errno));
		return false;
	}
	greeter.pid = pid;
	greeter.started = now();
	greeter_fd = p[0];
	fcntl(greeter_fd, F_SETFL, O_NONBLOCK);
	glen = 0;
	return true;
}

/* ---- Logging in ---- */

static const char *why_text(char why)
{
	switch (why) {
	case WHY_LOCKED: return "locked for a while after too many tries";
	case WHY_NOLOGIN: return "logins are off (nologin)";
	case WHY_PASSWORD_EXPIRED: return "the password has expired";
	case WHY_ACCOUNT_EXPIRED: return "the account has expired";
	case WHY_DENIED: return "the account may not log in here";
	default: return "the name or password was wrong";
	}
}

/* Check a login in a new worker. 1: they may log in (the worker waits, *who says who);
 * 0: no; -1: interrupted (g4-dm is stopping, or X has gone). */
static int check(bool automatic, Login *who)
{
	int sock = -1;
	pid_t pid = worker_start(&req, automatic, &sock);
	explicit_bzero(&req, sizeof req);
	if (pid < 0) {
		say("can't start a worker: %s", strerror(errno));
		return 0;
	}
	worker.pid = pid;
	worker.started = now();
	WorkerMsg m;
	bool got = false;
	double until = now() + CHECK_SECONDS;
	while (!got && worker.pid && !stopping && xsrv.pid && now() < until)
		if (wait_event(sock, ms_until(until)) && recv(sock, &m, sizeof m, MSG_DONTWAIT) == (ssize_t)sizeof m)
			got = true;
	if (got && m.kind == MSG_YES) {
		who->sock = sock;
		who->uid = m.uid;
		who->gid = m.gid;
		snprintf(who->name, sizeof who->name, "%s", m.name);
		return 1;
	}
	close(sock);
	if (!got && worker.pid && !stopping && xsrv.pid)
		say("the password check didn't finish in %d seconds", CHECK_SECONDS);
	/* A worker that said no is ending by itself; any other is stopped. */
	double grace = now() + (got ? 5 : 0);
	while (worker.pid && now() < grace)
		wait_event(-1, ms_until(grace));
	end_child(&worker, 0);
	if (stopping || !xsrv.pid)
		return -1;
	who->why = got ? m.why : 0;
	return 0;
}

static void run_session(Login *who)
{
	if (!x_reset()) {
		close(who->sock);              /* the worker sees it go, and ends without a session */
		double until = now() + 10;
		while (worker.pid && now() < until)
			wait_event(-1, ms_until(until));
		end_child(&worker, 0);
		return;
	}
	unsigned char go[1 + COOKIE_LEN] = {MSG_GO};
	memcpy(go + 1, cookie, COOKIE_LEN);
	if (send(who->sock, go, sizeof go, MSG_NOSIGNAL) != (ssize_t)sizeof go)
		say("couldn't tell the worker to go on: %s", strerror(errno));
	explicit_bzero(go, sizeof go);

	bool asked = false;
	double asked_at = 0;
	while (worker.pid) {
		if (wait_event(who->sock, asked ? 500 : -1)) {
			WorkerMsg m;
			ssize_t n = recv(who->sock, &m, sizeof m, MSG_DONTWAIT);
			if (n <= 0 && !(n < 0 && errno == EAGAIN)) {
				close(who->sock);
				who->sock = -1;
			}
		}
		if (!asked && worker.pid && (stopping || !xsrv.pid)) {
			if (!xsrv.pid)
				say("the X server stopped during %s's session", who->name);
			kill(worker.pid, SIGTERM);
			asked = true;
			asked_at = now();
		}
		if (asked && worker.pid && now() - asked_at > (hurry ? 3 : 8)) {
			say("the session's worker didn't finish: killing it");
			kill(worker.pid, SIGKILL);
			asked_at = now() + 60;     /* (once) */
		}
	}
	if (who->sock >= 0)
		close(who->sock);
	who->sock = -1;
	/* A worker that didn't finish its work leaves the session's processes to us. */
	if (!WIFEXITED(worker.status) || WEXITSTATUS(worker.status) != 0) {
		char how[80];
		ended_how(how, sizeof how, worker.status);
		say("the session's worker ended badly (%s): ending what's left of %s's session", how, who->name);
		end_descendants(getpid(), who->uid, hurry ? 500 : 2000, collect);
	}
}

/* ---- Restart, Shut Down and Sleep ---- */

/* Sleep, from the login window: the program asked for (elogind's suspend), its window
 * left as it is, to be there on waking. */
static void sleep_now(void)
{
	say("Sleep, from the login window");
	pid_t pid = fork();
	if (pid == 0) {
		child_defaults();
		stdio_to_log();
		closefrom(3);
		char *argv[] = {conf.sleep, conf.sleep_arg[0] ? conf.sleep_arg : NULL, NULL};
		char *env[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL};
		execve(conf.sleep, argv, env);
		_exit(127);
	}
	int st = 0;
	bool done = pid > 0 && wait_pid(pid, 60000, &st);
	if (pid > 0 && !done) {
		kill(pid, SIGKILL);
		wait_pid(pid, 1000, NULL);
	}
	if (!done || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
		say("%s %s didn't work", conf.sleep, conf.sleep_arg);
}

static void power(int action)
{
	const char *cmd = action == ACT_RESTART ? conf.restart : conf.shut_down;
	say("%s, from the login window", action == ACT_RESTART ? "Restart" : "Shut Down");
	greeter_stop();
	pid_t pid = fork();
	if (pid == 0) {
		child_defaults();
		stdio_to_log();
		closefrom(3);
		char *argv[] = {(char *)cmd, NULL};
		char *env[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL};
		execve(cmd, argv, env);
		_exit(127);
	}
	int st = 0;
	bool done = pid > 0 && wait_pid(pid, 60000, &st);
	if (pid > 0 && !done) {
		kill(pid, SIGKILL);
		wait_pid(pid, 1000, NULL);
	}
	if (!done || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
		say("%s didn't work: back to the login window", cmd);
		return;
	}
	/* The system is going down, and OpenRC will stop us; meanwhile the screen keeps
	 * the login window's picture. If nothing happens, the login window comes back. */
	double until = now() + 120;
	while (!stopping && now() < until)
		wait_event(-1, ms_until(until));
	if (!stopping)
		say("still here two minutes after %s: back to the login window", cmd);
}

/* ---- Round and round ---- */

enum { GREET_LOGIN, GREET_FAILED, GREET_AGAIN, GREET_OVER };

/* The login window until someone logs in (GREET_LOGIN), it fails (GREET_FAILED),
 * Restart or Shut Down was chosen (GREET_AGAIN), or X or g4-dm stops (GREET_OVER). */
static int greet(Login *who)
{
	if (!greeter_start())
		return GREET_FAILED;
	for (;;) {
		int ready = wait_event(greeter_fd, -1);
		if (stopping || !xsrv.pid) {
			if (!stopping)
				say("the X server stopped");
			greeter_stop();
			return GREET_OVER;
		}
		if (ready && greeter_fd >= 0) {
			ssize_t n = read(greeter_fd, gbuf + glen, sizeof gbuf - glen);
			if (n == 0) {
				close(greeter_fd);     /* it's going: its end comes below */
				greeter_fd = -1;
			} else if (n > 0) {
				glen += n;
				int p = greeter_parse(gbuf, glen, &req);
				if (p == 0 && glen == sizeof gbuf)
					p = -1;
				if (p != 0) {
					explicit_bzero(gbuf, sizeof gbuf);
					glen = 0;
				}
				if (p < 0) {
					explicit_bzero(&req, sizeof req);
					say("the login window sent something it shouldn't: starting it again");
					greeter_stop();
					return GREET_FAILED;
				}
				if (p > 0 && req.action == ACT_SLEEP) {
					explicit_bzero(&req, sizeof req);
					sleep_now();      /* (the login window stays: there on waking) */
					continue;
				}
				if (p > 0 && req.action != ACT_LOGIN) {
					int action = req.action;
					explicit_bzero(&req, sizeof req);
					power(action);
					greeter_stop();
					return GREET_AGAIN;
				}
				if (p > 0) {
					int v = check(false, who);
					if (v > 0) {
						greeter_stop();
						return GREET_LOGIN;
					}
					if (v == 0 && greeter.pid) {
						/* (the byte first: g4-login reads it when SIGUSR2 comes) */
						say("the login window is told: %s", why_text(who->why));
						if (who->why && greeter_fd >= 0 &&
						    send(greeter_fd, &who->why, 1, MSG_DONTWAIT | MSG_NOSIGNAL) == 1)
							kill(greeter.pid, SIGUSR2);
						else
							kill(greeter.pid, SIGUSR1);
					}
					continue;
				}
			}
		}
		if (!greeter.pid) {
			char how[80];
			ended_how(how, sizeof how, greeter.status);
			say("the login window stopped (%s) after %.0f seconds", how, now() - greeter.started);
			greeter_stop();
			return GREET_FAILED;
		}
	}
}

static void cleanup(void)
{
	greeter_stop();
	x_stop();
	rmdir(GREETER_DIR);
	if (!foreground)
		unlink(PID_FILE);
}

/* Five quick failures in a row: everything stops, and the first console says so. */
static void __attribute__((noreturn)) give_up(const char *why)
{
	say("giving up: %s", why);
	cleanup();
	if (conf.vt > 0) {
		char text[1024];
		int len = snprintf(text, sizeof text,
			"\r\n\n  G4 Linux: %s, so there's no login screen.\r\n"
			"  You can log in here with your name and password. What went wrong is in\r\n"
			"  /var/log/g4-dm.log and /var/log/Xorg.0.log. To try the login screen again:\r\n"
			"  sudo rc-service display-manager restart\r\n\n", why);
		int fd = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);
		if (fd >= 0) {
			ioctl(fd, VT_ACTIVATE, 1);
			close(fd);
		}
		fd = open("/dev/tty1", O_WRONLY | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
		if (fd >= 0) {
			if (write(fd, text, len) < 0) {
				/* nowhere else to say it */
			}
			close(fd);
		}
	}
	exit(1);
}

/* The Setup Assistant's hand-over (dm.h): read once, then gone, whatever came. 1: a whole
 * request is in req, to be checked as the login window's would be (the keychain is then
 * unlocked with its password, as at any login); 0: none, or nothing usable. Only a FIFO of
 * root's that nobody else can open is read; the password is never kept or logged. */
static bool handoff(void)
{
	struct stat st;
	if (lstat(HANDOFF, &st) != 0)
		return false;
	if (!S_ISFIFO(st.st_mode)) {
		say("%s isn't a pipe: left alone", HANDOFF);
		return false;
	}
	bool ours = st.st_uid == 0 && (st.st_mode & 077) == 0;
	int fd = ours ? open(HANDOFF, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC) : -1;
	unlink(HANDOFF);                       /* one time only */
	struct stat st2;
	if (fd >= 0 && (fstat(fd, &st2) != 0 || st2.st_ino != st.st_ino || st2.st_dev != st.st_dev)) {
		close(fd);
		fd = -1;
	}
	if (fd < 0) {
		say("the Setup Assistant's hand-over isn't root's alone: ignored");
		return false;
	}
	/* Its writer is waiting for us: it writes at once, then closes. */
	unsigned char buf[sizeof gbuf];
	size_t len = 0;
	double until = now() + 5;
	while (len < sizeof buf && !stopping && now() < until) {
		if (!wait_event(fd, ms_until(until)))
			continue;
		ssize_t n = read(fd, buf + len, sizeof buf - len);
		if (n > 0)
			len += (size_t)n;
		else if (n == 0 || (errno != EAGAIN && errno != EINTR))
			break;
	}
	close(fd);
	int p = greeter_parse(buf, len, &req);
	explicit_bzero(buf, sizeof buf);
	if (p != 1 || req.action != ACT_LOGIN) {
		explicit_bzero(&req, sizeof req);
		say("the Setup Assistant's hand-over had no login in it: the login window instead");
		return false;
	}
	char shown[NAME_MAX_LEN];
	plain_text(shown, sizeof shown, req.name);
	say("the Setup Assistant hands over to %s's first session", shown);
	return true;
}

static void run(void)
{
	bool first = true;
	int x_fails = 0, greeter_fails = 0;
	while (!stopping) {
		if (!x_start()) {
			if (stopping)
				break;
			if (++x_fails >= GIVE_UP_AFTER)
				give_up("the X server wouldn't start");
			pause_for(2000);
			continue;
		}
		Login who = {.sock = -1};
		bool in = false;
		if (first && handoff()) {
			in = check(false, &who) > 0;
			if (!in && !stopping && xsrv.pid)
				say("the hand-over's login didn't go through: showing the login window");
		}
		if (!in && first && conf.autologin[0]) {
			memset(&req, 0, sizeof req);
			snprintf(req.name, sizeof req.name, "%s", conf.autologin);
			say("logging in %s automatically", conf.autologin);
			in = check(true, &who) > 0;
			if (!in && !stopping && xsrv.pid)
				say("the automatic login didn't go through: showing the login window");
		}
		first = false;
		bool failed = false;
		while (!in && !failed && !stopping && xsrv.pid) {
			int g = greet(&who);
			if (g == GREET_LOGIN) {
				in = true;
			} else if (g == GREET_FAILED) {
				/* A fresh X server for the next one too: nothing the last one did
				 * to this one (its keyboard map, its font path, xhost) stays. */
				failed = true;
				greeter_fails = now() - greeter.started < FAST_SECONDS ? greeter_fails + 1 : 0;
				if (greeter_fails >= GIVE_UP_AFTER)
					give_up("the login window kept stopping");
			}
		}
		if (in) {
			greeter_fails = 0;
			run_session(&who);
		}
		/* X stopping by itself soon after it started is a failure too. */
		if (!xsrv.pid && !stopping && now() - xsrv.started < FAST_SECONDS) {
			if (++x_fails >= GIVE_UP_AFTER)
				give_up("the X server kept stopping");
		} else {
			x_fails = 0;
		}
		x_stop();
		if (failed)
			pause_for(1000);
	}
}

/* ---- Starting ---- */

static void daemonize(void)
{
	pid_t pid = fork();
	if (pid < 0) {
		say("can't go into the background: %s", strerror(errno));
		exit(1);
	}
	if (pid > 0) {
		/* Written before the parent returns, so OpenRC finds it at once. */
		char text[32];
		int len = snprintf(text, sizeof text, "%d\n", (int)pid);
		if (!write_file(PID_FILE, text, len, 0644, 0, 0))
			say("can't write %s: %s", PID_FILE, strerror(errno));
		_exit(0);
	}
	setsid();
	if (chdir("/") != 0)
		exit(1);
	int null = open("/dev/null", O_RDWR);
	if (null >= 0) {
		dup2(null, 0);
		dup2(null, 1);
		dup2(null, 2);
		if (null > 2)
			close(null);
	}
}

/* /run/g4-dm: root's, and only g4-dm's. Its lock is held as long as g4-dm runs, so
 * a second one stops here, before it touches the first one's cookie or login window. */
static int run_dir(void)
{
	struct stat st;
	if (mkdir(RUN_DIR, 0711) != 0 && errno != EEXIST)
		return -1;
	if (lstat(RUN_DIR, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != 0)
		return -1;
	chmod(RUN_DIR, 0711);       /* the login window passes through to its own folder */
	int fd = open(LOCK_FILE, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
		close(fd);
		return 0;
	}
	x_leftover();
	unlink(SERVER_AUTH);
	return 1;                   /* (fd stays open, and locked, until g4-dm ends) */
}

int main(int argc, char **argv)
{
	const char *conf_path = CONF_FILE;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-n")) {
			foreground = true;
		} else if (!strcmp(argv[i], "-c") && i + 1 < argc) {
			conf_path = argv[++i];
		} else if (!strcmp(argv[i], "--version")) {
			printf("g4-dm %s\n", DM_VERSION);
			return 0;
		} else {
			fprintf(stderr, "usage: g4-dm [-n] [-c FILE]\n"
				"G4 Linux's login screen; OpenRC starts it (rc-service display-manager start).\n");
			return 2;
		}
	}
	if (geteuid() != 0 || getuid() != 0) {
		fprintf(stderr, "g4-dm: only root can run the login screen\n");
		return 1;
	}
	umask(077);
	prctl(PR_SET_DUMPABLE, 0);         /* no core files, nor tracing: passwords pass through */
	mlock(gbuf, sizeof gbuf);
	mlock(&req, sizeof req);
	conf_defaults();
	log_echo = foreground;
	log_open();
	conf_load(conf_path);
	log_open();                        /* (the settings may name another log) */

	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGCHLD);
	sigaddset(&mask, SIGUSR1);
	sigaddset(&mask, SIGTERM);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGHUP);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	signal(SIGPIPE, SIG_IGN);
	/* (The lock is taken before going into the background, which keeps it: so a
	 * second g4-dm doesn't even write over the first one's PID file.) */
	int dir = run_dir();
	if (dir <= 0) {
		if (dir == 0)
			say("g4-dm is running already: not starting another");
		else
			say("can't use %s: %s", RUN_DIR, strerror(errno));
		return 1;
	}
	if (!foreground)
		daemonize();
	sigfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
	if (sigfd < 0) {
		say("can't watch for signals: %s", strerror(errno));
		return 1;
	}
	prctl(PR_SET_CHILD_SUBREAPER, 1);
	say("started (g4-dm %s)", DM_VERSION);
	run();
	cleanup();
	say("stopped");
	return 0;
}
