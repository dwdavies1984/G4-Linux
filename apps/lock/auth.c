/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-lock-auth: checks one password, for the lock screen (g4-lock).
 *
 * The password comes on standard input (the locker writes it and closes the pipe);
 * the answer goes to standard output: any of PAM's messages as "msg TEXT" lines, then
 * "ok" (and exit 0) or "fail" (exit 1). Only the person running it can be checked:
 * their name comes from their user ID, never from the command line or environment.
 *
 * PAM service "g4-lock" (/etc/pam.d/g4-lock). Not being root, pam_unix checks the
 * password through unix_chkpwd, which may only check its caller's own. */
#define _GNU_SOURCE
#include <security/pam_appl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#define PW_MAX 256

static char pw[PW_MAX];
static int asked;

/* PAM's words for the person, on one line. */
static void tell(const char *msg)
{
	char line[200];
	size_t k = 0;
	for (const char *p = msg; *p && k < sizeof line - 1; p++)
		line[k++] = *p == '\n' || *p == '\r' ? ' ' : *p;
	while (k && line[k - 1] == ' ')
		k--;
	line[k] = 0;
	if (k)
		printf("msg %s\n", line);
	fflush(stdout);
}

static int converse(int n, const struct pam_message **msg, struct pam_response **resp, void *data)
{
	(void)data;
	if (n <= 0 || n > PAM_MAX_NUM_MSG)
		return PAM_CONV_ERR;
	struct pam_response *r = calloc(n, sizeof *r);
	if (!r)
		return PAM_BUF_ERR;
	for (int i = 0; i < n; i++) {
		switch (msg[i]->msg_style) {
		case PAM_PROMPT_ECHO_OFF:
			/* The password, once. A second question (a new password, a code)
			 * can't be answered from the lock screen. */
			if (asked++)
				goto fail;
			r[i].resp = strdup(pw);
			if (!r[i].resp)
				goto fail;
			break;
		case PAM_PROMPT_ECHO_ON:
			goto fail;
		case PAM_ERROR_MSG:
		case PAM_TEXT_INFO:
			tell(msg[i]->msg);
			break;
		default:
			goto fail;
		}
	}
	*resp = r;
	return PAM_SUCCESS;
fail:
	for (int i = 0; i < n; i++)
		if (r[i].resp) {
			explicit_bzero(r[i].resp, strlen(r[i].resp));
			free(r[i].resp);
		}
	free(r);
	return PAM_CONV_ERR;
}

static int done(int ok)
{
	explicit_bzero(pw, sizeof pw);
	puts(ok ? "ok" : "fail");
	fflush(stdout);
	return ok ? 0 : 1;
}

int main(void)
{
	/* Never in swap, never in a core file. */
	mlock(pw, sizeof pw);
	struct rlimit none = {0, 0};
	setrlimit(RLIMIT_CORE, &none);

	size_t len = 0;
	ssize_t got;
	while (len < sizeof pw - 1 && (got = read(0, pw + len, sizeof pw - 1 - len)) > 0)
		len += got;
	pw[len] = 0;
	if (strlen(pw) != len)          /* no NULs in a password */
		return done(0);

	struct passwd *me = getpwuid(getuid());
	if (!me || !me->pw_name)
		return done(0);
	char user[256];
	snprintf(user, sizeof user, "%s", me->pw_name);

	struct pam_conv conv = {converse, NULL};
	pam_handle_t *h = NULL;
	int rc = pam_start("g4-lock", user, &conv, &h);
	if (rc != PAM_SUCCESS)
		return done(0);
	const char *display = getenv("DISPLAY");
	if (display && *display)
		pam_set_item(h, PAM_TTY, display);
	pam_set_item(h, PAM_RUSER, user);

	rc = pam_authenticate(h, 0);
	if (rc == PAM_SUCCESS) {
		int acct = pam_acct_mgmt(h, 0);
		if (acct == PAM_NEW_AUTHTOK_REQD)
			tell("Your password has expired: change it soon.");
		else if (acct != PAM_SUCCESS)
			rc = acct;
	}
	if (rc == PAM_SUCCESS)
		pam_setcred(h, PAM_REFRESH_CRED);
	else if (rc == PAM_MAXTRIES || rc == PAM_PERM_DENIED || rc == PAM_ACCT_EXPIRED)
		tell(pam_strerror(h, rc));
	pam_end(h, rc);
	return done(rc == PAM_SUCCESS);
}
