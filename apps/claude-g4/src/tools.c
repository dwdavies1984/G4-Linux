/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "tools.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define OUTPUT_CAP (4 * 1024 * 1024) /* keep at most this much of a command's output */

void bash_init(bash_session *b)
{
	b->pid = 0;
	b->to_fd = b->from_fd = -1;
	b->script[0] = '\0';
}

static int write_all(int fd, const char *s, size_t n)
{
	while (n) {
		ssize_t w = write(fd, s, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		s += w;
		n -= (size_t)w;
	}
	return 0;
}

static int bash_start(bash_session *b)
{
	int in[2], out[2];
	if (pipe2(in, O_CLOEXEC))
		return -1;
	if (pipe2(out, O_CLOEXEC)) {
		close(in[0]);
		close(in[1]);
		return -1;
	}
	pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		/* A session of its own: no terminal to read from, and its own
		 * process group so a stuck command can be stopped as a group. */
		setsid();
		dup2(in[0], 0);
		dup2(out[1], 1);
		dup2(out[1], 2);
		signal(SIGPIPE, SIG_DFL);
		signal(SIGINT, SIG_DFL);
		setenv("PAGER", "cat", 1);
		setenv("GIT_PAGER", "cat", 1);
		setenv("TERM", "dumb", 1);
		setenv("CLAUDE_G4", "1", 1);
		execl("/bin/bash", "bash", "--noprofile", "--norc", (char *)NULL);
		_exit(127);
	}
	close(in[0]);
	close(out[1]);
	b->pid = pid;
	b->to_fd = in[1];
	b->from_fd = out[0];
	const char *tmp = getenv("TMPDIR");
	snprintf(b->script, sizeof b->script, "%s/claude-g4-%d-%d.sh", tmp && *tmp ? tmp : "/tmp",
		 (int)getpid(), (int)pid);
	/* Ctrl-C stops the running command but not the shell itself. */
	const char *setup = "trap : INT\n";
	return write_all(b->to_fd, setup, strlen(setup));
}

void bash_stop(bash_session *b)
{
	if (b->pid > 0) {
		kill(-b->pid, SIGKILL);
		waitpid(b->pid, NULL, 0);
	}
	if (b->to_fd >= 0)
		close(b->to_fd);
	if (b->from_fd >= 0)
		close(b->from_fd);
	if (b->script[0])
		unlink(b->script);
	bash_init(b);
}

/* Keep the start and end of a runaway command's output. */
static void cap_output(buf_t *out)
{
	size_t head = OUTPUT_CAP / 4, tail = OUTPUT_CAP / 4;
	static const char note[] = "\n[... output dropped here ...]\n";
	size_t nl = sizeof note - 1;
	memmove(out->s + head + nl, out->s + out->len - tail, tail);
	memcpy(out->s + head, note, nl);
	out->len = head + nl + tail;
	out->s[out->len] = '\0';
}

int bash_exec(bash_session *b, const char *command, int timeout_s,
	      volatile sig_atomic_t *stop, buf_t *out, int *status)
{
	*status = 0;
	if (b->pid <= 0 && bash_start(b) < 0) {
		bash_stop(b);
		return BASH_FAILED;
	}

	/* The command goes in a file the shell sources, so any syntax works and
	 * cd, exports and functions stay in the shell. A marker with a random
	 * part shows where its output ends, followed by its exit status. */
	int fd = open(b->script, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return BASH_FAILED;
	int bad = write_all(fd, command, strlen(command)) || write_all(fd, "\n", 1);
	close(fd);
	if (bad)
		return BASH_FAILED;

	char marker[64];
	snprintf(marker, sizeof marker, "__CLAUDE_G4_%08lx%08lx__",
		 (unsigned long)random() & 0xffffffffUL, (unsigned long)random() & 0xffffffffUL);
	buf_t line;
	buf_init(&line);
	buf_printf(&line, "source '%s' < /dev/null; __claude_rc=$?; printf '\\n%%s %%d\\n' '%s' \"$__claude_rc\"\n",
		   b->script, marker);
	bad = write_all(b->to_fd, line.s, line.len);
	buf_free(&line);
	if (bad) {
		bash_stop(b);
		return BASH_EXITED;
	}

	size_t mlen = strlen(marker), searched = 0; /* no marker starts before searched */
	time_t deadline = time(NULL) + timeout_s, grace = 0;
	int stopped = 0;
	char chunk[8192];
	for (;;) {
		if (out->len >= mlen) {
			char *m = memmem(out->s + searched, out->len - searched, marker, mlen);
			if (m && memchr(m + mlen, '\n', (size_t)(out->s + out->len - (m + mlen)))) {
				*status = atoi(m + mlen);
				size_t end = (size_t)(m - out->s);
				if (end && out->s[end - 1] == '\n') /* the newline the marker line added */
					end--;
				out->len = end;
				out->s[end] = '\0';
				if (!stopped)
					return BASH_DONE;
				return (stop && *stop) ? BASH_INTERRUPTED : BASH_TIMEOUT;
			}
			searched = m ? (size_t)(m - out->s) : out->len - mlen + 1;
		}

		time_t now = time(NULL);
		if (!stopped && ((stop && *stop) || now >= deadline)) {
			/* Stop the command. The shell traps INT, so it survives and
			 * reports back; give it two seconds. */
			kill(-b->pid, SIGINT);
			stopped = 1;
			grace = now + 2;
		} else if (stopped && now >= grace) {
			bash_stop(b); /* it wouldn't stop: end the whole session */
			return (stop && *stop) ? BASH_INTERRUPTED : BASH_TIMEOUT;
		}

		struct pollfd p = { .fd = b->from_fd, .events = POLLIN };
		int pr = poll(&p, 1, 200);
		if (pr < 0 && errno != EINTR) {
			bash_stop(b);
			return BASH_FAILED;
		}
		if (pr <= 0)
			continue;
		ssize_t n = read(b->from_fd, chunk, sizeof chunk);
		if (n < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (n <= 0) { /* the shell exited, perhaps through the command's own exit */
			bash_stop(b);
			return BASH_EXITED;
		}
		buf_append(out, chunk, (size_t)n);
		if (out->len > OUTPUT_CAP) {
			cap_output(out);
			searched = out->len > (size_t)n + mlen ? out->len - (size_t)n - mlen : 0;
		}
	}
}
