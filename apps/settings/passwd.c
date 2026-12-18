/* SPDX-License-Identifier: GPL-2.0-or-later */
/* passwd.c: changing the account's password through passwd(1), in a pseudo-terminal,
 * as a person would at a console. passwd is setuid root and asks PAM, so the system's
 * own rules hold (G4 Linux's PAM asks pam_passwdqc whether the new one is strong
 * enough); System Settings never sees /etc/shadow, and needs no helper for this.
 *
 * It answers the prompts by what they ask: "Current password:" gets the old one,
 * "New password:" or "Enter new password:" the new, and "Retype new password:" or
 * "Re-type new password:" the new again. A second "new" prompt means the new one was
 * refused (too weak, say): it stops there and says what passwd said. */
#define _GNU_SOURCE
#include "settings.h"

#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <pty.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#ifdef HAVE_KEYCHAIN
#include "kc-client.h"
#endif

typedef struct {
	int fd;
	GPid pid;
	GString *out;           /* all passwd said */
	gsize answered;         /* how much of it had been answered */
	gsize last_answer;      /* where it stood when the last answer went: what it said after is about that */
	char *old_pw, *new_pw;
	gboolean sent_old, sent_new, sent_again, refused, exited, eof;
	int status;
	guint io, timer, child;
	PasswdDone done;
	gpointer data;
} Passwd;

static void forget(char **s)
{
	if (*s) {
		explicit_bzero(*s, strlen(*s));
		g_free(*s);
		*s = NULL;
	}
}

/* What passwd said after the last answer, less its prompts: for the person to read
 * ("Weak password: too short.", not pam_passwdqc's whole introduction). */
static char *said(Passwd *p)
{
	GString *s = g_string_new(NULL);
	g_auto(GStrv) lines = g_strsplit(p->out->str + MIN(p->last_answer, p->out->len), "\n", -1);
	for (char **l = lines; *l; l++) {
		char *t = g_strstrip(*l);
		g_autofree char *low = g_ascii_strdown(t, -1);
		if (!*t || g_str_has_suffix(t, ":") || g_str_has_prefix(low, "changing password") ||
		    g_str_has_prefix(low, "(current)") || g_str_has_prefix(low, "try again") || g_str_has_suffix(low, "password unchanged"))
			continue;
		/* passwd's own name in front of its messages, as "passwd: ..." */
		const char *m = g_str_has_prefix(t, "passwd: ") ? t + 8 : t;
		if (s->len)
			g_string_append_c(s, ' ');
		g_string_append(s, m);
	}
	return g_string_free(s, FALSE);
}

#ifdef HAVE_KEYCHAIN
/* The login keychain follows the login password: its master key re-wrapped with the new
 * one (docs/park/keychain.md). On a thread, as it takes scrypt twice (a second or so on a
 * G4). If the keychain's password already differed, it's left as it is, and the next
 * login offers to update it. Neither password is written anywhere. */
typedef struct {
	char *old_pw, *new_pw;
} Rewrap;

static gpointer rewrap(gpointer u)
{
	Rewrap *r = u;
	int rc = kc_passwd(r->old_pw, r->new_pw);
	if (rc != KC_OK && rc != KC_NOSERVICE && rc != KC_NONE)
		g_message("the keychain's password wasn't changed with the login password: %s", kc_strerror(rc));
	explicit_bzero(r->old_pw, strlen(r->old_pw));
	explicit_bzero(r->new_pw, strlen(r->new_pw));
	g_free(r->old_pw);
	g_free(r->new_pw);
	g_free(r);
	return NULL;
}
#endif

static void finish(Passwd *p, gboolean ok, const char *why)
{
	if (p->io)
		g_source_remove(p->io);
	if (p->timer)
		g_source_remove(p->timer);
	p->io = p->timer = 0;
	if (p->fd >= 0)
		close(p->fd);
	p->fd = -1;
#ifdef HAVE_KEYCHAIN
	if (ok && p->old_pw && p->new_pw) {
		Rewrap *r = g_new(Rewrap, 1);
		r->old_pw = g_strdup(p->old_pw);
		r->new_pw = g_strdup(p->new_pw);
		g_thread_unref(g_thread_new("keychain", rewrap, r));
	}
#endif
	forget(&p->old_pw);
	forget(&p->new_pw);
	g_autofree char *text = why ? g_strdup(why) : said(p);
	if (!ok && (!text || !*text)) {
		g_free(text);
		text = g_strdup("passwd didn't change it.");
	}
	p->done(ok, ok ? NULL : text, p->data);
	g_string_free(p->out, TRUE);
	if (!p->child)
		g_free(p);
	else
		p->done = NULL;    /* (freed when the child watch ends) */
}

static void answer(Passwd *p, const char *pw)
{
	if (write(p->fd, pw, strlen(pw)) < 0 || write(p->fd, "\n", 1) < 0) {
		/* (passwd has gone: its exit says why) */
	}
	p->answered = p->last_answer = p->out->len;
}

/* Has passwd asked something since the last answer? Then answer it. */
static void look(Passwd *p)
{
	const char *since = p->out->str + p->answered;
	g_autofree char *t = g_strstrip(g_strdup(since));
	if (!g_str_has_suffix(t, ":"))
		return;
	const char *nl = strrchr(t, '\n');
	g_autofree char *prompt = g_ascii_strdown(nl ? nl + 1 : t, -1);
	if (!strstr(prompt, "password"))
		return;
	if (strstr(prompt, "retype") || strstr(prompt, "re-type") || strstr(prompt, "again") || strstr(prompt, "repeat") ||
	    strstr(prompt, "confirm")) {
		p->sent_again = TRUE;
		answer(p, p->new_pw);
	} else if (strstr(prompt, "new")) {
		if (p->sent_new) {
			/* Asked again: the new one was refused. */
			p->refused = TRUE;
			kill(p->pid, SIGTERM);
			p->answered = p->out->len;
			return;
		}
		p->sent_new = TRUE;
		answer(p, p->new_pw);
	} else if (!p->sent_old) {
		p->sent_old = TRUE;
		answer(p, p->old_pw);
	} else {
		p->refused = TRUE;
		kill(p->pid, SIGTERM);
		p->answered = p->out->len;
	}
}

static void maybe_done(Passwd *p)
{
	if (!p->exited || !p->eof || !p->done)
		return;
	gboolean ok = WIFEXITED(p->status) && WEXITSTATUS(p->status) == 0 && !p->refused && p->sent_new;
	if (!ok && p->sent_old && !p->sent_new) {
		g_autofree char *s = said(p);
		g_autofree char *low = g_ascii_strdown(s, -1);
		if (strstr(low, "authentication") || strstr(low, "incorrect") || !*s) {
			finish(p, FALSE, "The current password isn't right.");
			return;
		}
	}
	finish(p, ok, NULL);
}

/* Read what passwd has said; FALSE at the end (EOF, or EIO on a pseudo-terminal once
 * passwd has gone). */
static gboolean drain(Passwd *p)
{
	char buf[1024];
	ssize_t n;
	while ((n = read(p->fd, buf, sizeof buf)) > 0) {
		g_string_append_len(p->out, buf, n);
		if (p->out->len > 64 * 1024)
			return FALSE;
	}
	return n < 0 && errno == EAGAIN;
}

static gboolean on_output(int fd, GIOCondition c, gpointer u)
{
	(void)fd;
	Passwd *p = u;
	gboolean more = drain(p);
	look(p);
	if (more && !(c & (G_IO_HUP | G_IO_ERR)))
		return G_SOURCE_CONTINUE;
	p->io = 0;
	p->eof = TRUE;
	maybe_done(p);
	return G_SOURCE_REMOVE;
}

static void on_child_exit(GPid pid, int status, gpointer u)
{
	Passwd *p = u;
	g_spawn_close_pid(pid);
	p->child = 0;
	p->exited = TRUE;
	p->status = status;
	if (!p->done) {
		g_free(p);
		return;
	}
	/* What's left to read, then done. */
	if (p->io) {
		g_source_remove(p->io);
		p->io = 0;
		drain(p);
		p->eof = TRUE;
	}
	maybe_done(p);
}

static gboolean on_timeout(gpointer u)
{
	Passwd *p = u;
	p->timer = 0;
	kill(p->pid, SIGKILL);
	finish(p, FALSE, "passwd stopped answering.");
	return G_SOURCE_REMOVE;
}

void passwd_change(const char *old_pw, const char *new_pw, PasswdDone done, gpointer data)
{
	const char *prog = g_getenv("G4_SETTINGS_PASSWD");      /* (a stand-in, for the tests) */
	if (!prog || !*prog)
		prog = "/usr/bin/passwd";
	/* Everything the child needs, made before fork(): after it, only exec. */
	char *argv[] = {(char *)prog, NULL};
	char *envp[] = {"LC_ALL=C", "LANG=C", "PATH=/usr/bin:/bin", "TERM=dumb", NULL};
	struct termios tio;
	memset(&tio, 0, sizeof tio);
	cfmakeraw(&tio);
	tio.c_lflag = ECHO | ICANON;     /* a plain line terminal: passwd turns the echo off itself */
	tio.c_iflag = ICRNL;
	tio.c_oflag = 0;
	tio.c_cflag = CS8 | CREAD;
	int fd = -1;
	pid_t pid = forkpty(&fd, NULL, &tio, NULL);
	if (pid < 0) {
		done(FALSE, "Couldn't start passwd.", data);
		return;
	}
	if (pid == 0) {
		execve(prog, argv, envp);
		_exit(127);
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	Passwd *p = g_new0(Passwd, 1);
	p->fd = fd;
	p->pid = pid;
	p->out = g_string_new(NULL);
	p->old_pw = g_strdup(old_pw);
	p->new_pw = g_strdup(new_pw);
	p->done = done;
	p->data = data;
	p->io = g_unix_fd_add(fd, G_IO_IN | G_IO_HUP | G_IO_ERR, on_output, p);
	p->child = g_child_watch_add(pid, on_child_exit, p);
	p->timer = g_timeout_add_seconds(30, on_timeout, p);
}
