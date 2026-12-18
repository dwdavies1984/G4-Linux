/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The bash tool: one long-lived shell, so cd and variables carry over
 * between Claude's commands, as Anthropic's bash tool expects. */
#ifndef TOOLS_H
#define TOOLS_H

#include <signal.h>
#include <sys/types.h>

#include "buf.h"

typedef struct {
	pid_t pid;
	int to_fd, from_fd;
	char script[256];
} bash_session;

enum { BASH_DONE = 0, BASH_TIMEOUT = 1, BASH_INTERRUPTED = 2, BASH_EXITED = 3, BASH_FAILED = -1 };

void bash_init(bash_session *b);
/* Runs command; output (stdout and stderr together) goes to out. Returns one
 * of the BASH_ values; *status is the exit status when it is BASH_DONE. */
int bash_exec(bash_session *b, const char *command, int timeout_s,
	      volatile sig_atomic_t *stop, buf_t *out, int *status);
void bash_stop(bash_session *b);

#endif
