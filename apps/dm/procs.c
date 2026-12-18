/* SPDX-License-Identifier: GPL-2.0-or-later */
/* procs.c: finding and ending processes, and doing things as another account.
 *
 * A session's processes are found by descent, not by process group: g4-dm and each
 * session's worker are "child subreapers" (prctl), so whatever a session starts,
 * however it detaches itself (setsid, a double fork), stays a descendant of its
 * worker. At logout every descendant running as the person is ended. Ones running as
 * someone else (an update started from the App Store, which runs as root through
 * pkexec) are left to finish. */
#define _GNU_SOURCE
#include "dm.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
	pid_t pid, ppid;
	bool mine;              /* runs as the person (real, effective or saved user ID) */
	bool alive;             /* not a zombie */
	bool below;             /* descended from the root we're asked about */
} Proc;

/* One process from /proc: its parent and state from stat, its user IDs from status. */
static bool read_proc(pid_t pid, uid_t uid, Proc *p)
{
	char path[64], buf[1024];
	snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0)
		return false;
	buf[n] = 0;
	char *close_paren = strrchr(buf, ')');       /* the name may hold spaces and brackets */
	char state;
	int ppid;
	if (!close_paren || sscanf(close_paren + 1, " %c %d", &state, &ppid) != 2)
		return false;
	p->pid = pid;
	p->ppid = ppid;
	p->alive = state != 'Z' && state != 'X';
	p->mine = false;
	p->below = false;

	snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
	FILE *f = fopen(path, "re");
	if (!f)
		return false;
	char line[256];
	while (fgets(line, sizeof line, f)) {
		unsigned r, e, s, fs;
		if (sscanf(line, "Uid: %u %u %u %u", &r, &e, &s, &fs) == 4) {
			p->mine = r == uid || e == uid || s == uid;
			break;
		}
	}
	fclose(f);
	return true;
}

/* Send sig (0: just count) to every living descendant of root that runs as uid. */
int signal_descendants(pid_t root, uid_t uid, int sig)
{
	DIR *d = opendir("/proc");
	if (!d)
		return 0;
	Proc *all = NULL;
	size_t n = 0, cap = 0;
	struct dirent *e;
	while ((e = readdir(d))) {
		char *end;
		long pid = strtol(e->d_name, &end, 10);
		if (*end || pid <= 1)
			continue;
		if (n == cap) {
			size_t want = cap ? cap * 2 : 256;
			Proc *grown = realloc(all, want * sizeof *grown);
			if (!grown)
				break;
			all = grown;
			cap = want;
		}
		if (read_proc((pid_t)pid, uid, &all[n]))
			n++;
	}
	closedir(d);

	/* Which are below root: its children, their children, and so on. */
	for (bool changed = true; changed;) {
		changed = false;
		for (size_t i = 0; i < n; i++) {
			if (all[i].below)
				continue;
			bool b = all[i].ppid == root;
			for (size_t j = 0; !b && j < n; j++)
				b = all[j].below && all[j].pid == all[i].ppid;
			if (b)
				all[i].below = changed = true;
		}
	}
	int count = 0;
	for (size_t i = 0; i < n; i++) {
		if (!all[i].below || !all[i].mine || !all[i].alive || all[i].pid == getpid())
			continue;
		count++;
		if (sig) {
			kill(all[i].pid, sig);
			if (sig == SIGTERM || sig == SIGHUP)
				kill(all[i].pid, SIGCONT);     /* a stopped one can't act on it otherwise */
		}
	}
	free(all);
	return count;
}

/* Ask them all to finish: SIGHUP and SIGTERM (and SIGCONT, for any that are stopped). */
void ask_descendants(pid_t root, uid_t uid)
{
	signal_descendants(root, uid, SIGHUP);
	signal_descendants(root, uid, SIGTERM);
}

/* Wait at most grace_ms for them all to have gone. true: none left.
 * reap: collects our own children as they end (each caller keeps its own books). */
bool wait_descendants(pid_t root, uid_t uid, int grace_ms, void (*reap)(void))
{
	double until = now() + grace_ms / 1000.0;
	for (;;) {
		if (reap)
			reap();
		if (!signal_descendants(root, uid, 0))
			return true;
		if (now() >= until)
			return false;
		nap(50);
	}
}

/* End them all: asked first, a moment to tidy up, then SIGKILL for any left. */
void end_descendants(pid_t root, uid_t uid, int grace_ms, void (*reap)(void))
{
	if (!signal_descendants(root, uid, 0))
		return;
	ask_descendants(root, uid);
	if (wait_descendants(root, uid, grace_ms, reap))
		return;
	int left = signal_descendants(root, uid, 0);
	say("%d of the session's processes didn't stop when asked: killing them", left);
	/* Again until none are left: one may be starting another as we go. */
	double until = now() + 3;
	while (now() < until && signal_descendants(root, uid, SIGKILL)) {
		nap(50);
		if (reap)
			reap();
	}
	if (signal_descendants(root, uid, 0))
		say("some of the session's processes couldn't be stopped");
}

/* fork, and in the child become uid/gid (no other groups) for good. Returns as fork
 * does; a child that can't change who it is exits at once. */
pid_t fork_as(uid_t uid, gid_t gid)
{
	pid_t pid = fork();
	if (pid != 0)
		return pid;
	child_defaults();
	if (setgroups(0, NULL) != 0 || setgid(gid) != 0 || setuid(uid) != 0 ||
	    getuid() != uid || geteuid() != uid || getgid() != gid || getegid() != gid ||
	    (uid != 0 && setuid(0) == 0))
		_exit(126);
	return 0;
}

/* Wait for one child, at most ms (-1: as long as it takes). */
bool wait_pid(pid_t pid, int ms, int *status)
{
	double until = now() + ms / 1000.0;
	for (;;) {
		int st;
		pid_t r = waitpid(pid, &st, WNOHANG);
		if (r == pid) {
			if (status)
				*status = st;
			return true;
		}
		if (r < 0 && errno != EINTR)
			return true;                   /* not ours, or already collected */
		if (ms >= 0 && now() >= until)
			return false;
		nap(10);
	}
}

/* Every process of an account that's only ever the login window's: kill(-1) as that
 * account reaches all of them, and nothing else. */
void kill_all_of(uid_t uid, gid_t gid)
{
	pid_t pid = fork_as(uid, gid);
	if (pid == 0) {
		kill(-1, SIGKILL);
		_exit(0);
	}
	if (pid > 0 && !wait_pid(pid, 5000, NULL)) {
		kill(pid, SIGKILL);
		wait_pid(pid, 1000, NULL);
	}
}

static int remove_one(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
	(void)st;
	if (ftw->level == 0)
		return 0;                            /* the folder itself stays */
	if (type == FTW_DP)
		rmdir(path);
	else
		unlink(path);
	return 0;
}

/* Empty a folder the login window could write in, as its own account, so nothing it
 * put there (a link to somewhere else, say) can make root touch another file. */
void empty_dir_as(const char *dir, uid_t uid, gid_t gid)
{
	pid_t pid = fork_as(uid, gid);
	if (pid == 0) {
		nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS | FTW_MOUNT);
		_exit(0);
	}
	if (pid > 0 && !wait_pid(pid, 10000, NULL)) {
		kill(pid, SIGKILL);
		wait_pid(pid, 1000, NULL);
	}
}
