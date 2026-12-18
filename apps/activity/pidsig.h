/* SPDX-License-Identifier: GPL-2.0-or-later */
/* pidsig.h: send a signal to a process only if it is still the one that was meant.
 *
 * A process is named by its PID and the time it started (field 22 of /proc/PID/stat,
 * in clock ticks after boot). A PID is used again once its process has gone, so the
 * start time is checked as well. Where Linux has pidfds (5.3 and later), the process is
 * held by one before it is checked, and signalled through it, so nothing can take its
 * PID in between. Shared by Activity Monitor and its helper, g4-activity-signal. */
#pragma once

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#define PIDSIG_KTHREAD 0x00200000UL     /* PF_KTHREAD: one of the kernel's own threads */

typedef struct {
	char state;
	int ppid;
	unsigned long flags;
	unsigned long long start;
} PidInfo;

/* /proc/PID/stat's state, parent, flags and start time. 0 if read; -1: no such process. */
static inline int pid_info(int pid, PidInfo *out)
{
	char path[40], buf[1024];
	snprintf(path, sizeof path, "/proc/%d/stat", pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = 0;
	/* The name, in brackets, may hold spaces and brackets of its own: the fields
	 * start after the last ')'. Then: 3 state, 4 parent, 5-8, 9 flags, 10-21, 22 start. */
	char *p = strrchr(buf, ')');
	if (!p || p[1] != ' ' || !p[2])
		return -1;
	p += 2;
	out->state = *p++;
	char *end;
	for (int field = 4; field <= 22; field++) {
		while (*p == ' ')
			p++;
		if (!*p)
			return -1;
		unsigned long long v = strtoull(*p == '-' ? p + 1 : p, &end, 10);
		if (end == p)
			return -1;
		if (field == 4)
			out->ppid = (int)v;
		else if (field == 9)
			out->flags = (unsigned long)v;
		else if (field == 22)
			out->start = v;
		p = end;
	}
	return 0;
}

/* Sends SIG to PID if it is the process that started at START. 0 if sent; ESRCH if it
 * has gone (or its PID is now another's); else why not (EPERM: not allowed). */
static inline int pid_signal_checked(int pid, unsigned long long start, int sig)
{
	PidInfo pi;
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
	int pfd = (int)syscall(SYS_pidfd_open, pid, 0);
	if (pfd >= 0) {
		int e = 0;
		if (pid_info(pid, &pi) || pi.start != start)
			e = ESRCH;
		else if (syscall(SYS_pidfd_send_signal, pfd, sig, NULL, 0) != 0)
			e = errno;
		close(pfd);
		return e;
	}
	if (errno == ESRCH)
		return ESRCH;
	/* ENOSYS (an older kernel): check, then kill(), as close together as can be. */
#endif
	if (pid_info(pid, &pi) || pi.start != start)
		return ESRCH;
	return kill(pid, sig) ? errno : 0;
}

/* The signals Activity Monitor sends, by the names the helper is given. */
static const struct { const char *name; int sig; } PIDSIG_SIGNALS[] = {
	{"TERM", SIGTERM}, {"KILL", SIGKILL}, {"HUP", SIGHUP}, {"INT", SIGINT}, {"QUIT", SIGQUIT},
	{"STOP", SIGSTOP}, {"CONT", SIGCONT}, {"USR1", SIGUSR1}, {"USR2", SIGUSR2},
};

static inline int pidsig_by_name(const char *name)
{
	if (!strncmp(name, "SIG", 3))
		name += 3;
	for (size_t i = 0; i < sizeof PIDSIG_SIGNALS / sizeof PIDSIG_SIGNALS[0]; i++)
		if (!strcmp(name, PIDSIG_SIGNALS[i].name))
			return PIDSIG_SIGNALS[i].sig;
	return 0;
}

static inline const char *pidsig_name(int sig)
{
	for (size_t i = 0; i < sizeof PIDSIG_SIGNALS / sizeof PIDSIG_SIGNALS[0]; i++)
		if (PIDSIG_SIGNALS[i].sig == sig)
			return PIDSIG_SIGNALS[i].name;
	return NULL;
}
