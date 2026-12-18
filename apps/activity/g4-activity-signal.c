/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-activity-signal: Activity Monitor's helper for quitting another person's process.
 *
 *   pkexec /usr/libexec/g4linux/g4-activity-signal SIGNAL PID STARTTIME
 *
 * It runs as root (through pkexec, after polkit has asked for an administrator's
 * password: org.g4linux.activity.signal), so it does one thing and checks everything
 * first: SIGNAL is one of a few (TERM, KILL, HUP, INT, QUIT, STOP, CONT, USR1, USR2);
 * PID is a plain number above 1, and not this helper or what started it; the process
 * is there, is not part of the kernel, and started at STARTTIME (field 22 of
 * /proc/PID/stat), so a PID that has since been given to another process is never
 * signalled. Then it sends the signal through a pidfd (pidsig.h).
 *
 * It exits 0 when the signal was sent; 2 for arguments it won't take; 3 for a process
 * it won't signal; 4 when the process has gone; 5 when sending failed. (pkexec itself
 * uses 126 and 127, for a password not given.) */
#include "pidsig.h"

#include <ctype.h>

static int refuse(int code, const char *what)
{
	fprintf(stderr, "g4-activity-signal: %s\n", what);
	return code;
}

/* A plain decimal number, nothing else: no sign, no spaces, no hex, not too long. */
static int plain_number(const char *s, size_t max_digits, unsigned long long *out)
{
	size_t n = strlen(s);
	if (!n || n > max_digits)
		return 0;
	for (size_t i = 0; i < n; i++)
		if (!isdigit((unsigned char)s[i]))
			return 0;
	if (n > 1 && s[0] == '0')
		return 0;
	errno = 0;
	*out = strtoull(s, NULL, 10);
	return errno == 0;
}

int main(int argc, char **argv)
{
	if (argc != 4)
		return refuse(2, "usage: g4-activity-signal SIGNAL PID STARTTIME");
	int sig = pidsig_by_name(argv[1]);
	if (!sig)
		return refuse(2, "that signal isn't one Activity Monitor sends (TERM, KILL, HUP, INT, QUIT, STOP, CONT, USR1, USR2)");
	unsigned long long pid, start;
	if (!plain_number(argv[2], 9, &pid) || pid > 0x3fffffff)
		return refuse(2, "the PID must be a plain number");
	if (!plain_number(argv[3], 20, &start))
		return refuse(2, "the start time must be a plain number");
	if (pid <= 1)
		return refuse(3, "won't signal PID 1 (init) or below: that would stop the whole system");
	if ((pid_t)pid == getpid() || (pid_t)pid == getppid())
		return refuse(3, "won't signal itself or what started it");

	PidInfo pi;
	if (pid_info((int)pid, &pi))
		return refuse(4, "there's no such process (it has quit already)");
	/* The kernel's own threads: marked so, or children of kthreadd, or with no program
	 * (exe can't be read for another reason when this isn't root: that's no sign). */
	char exe[48], target[8];
	snprintf(exe, sizeof exe, "/proc/%llu/exe", pid);
	int no_program = readlink(exe, target, sizeof target) < 0 && errno == ENOENT;
	if ((pi.flags & PIDSIG_KTHREAD) || pid == 2 || pi.ppid == 2 || no_program)
		return refuse(3, "that is part of the kernel, which can't be quit");
	if (pi.start != start)
		return refuse(4, "that process has quit, and its PID now belongs to another: nothing was sent");

	int e = pid_signal_checked((int)pid, start, sig);
	if (e == ESRCH)
		return refuse(4, "the process quit before the signal could be sent");
	if (e) {
		fprintf(stderr, "g4-activity-signal: couldn't send SIG%s to %llu: %s\n", pidsig_name(sig), pid, strerror(e));
		return 5;
	}
	return 0;
}
