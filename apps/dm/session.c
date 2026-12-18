/* SPDX-License-Identifier: GPL-2.0-or-later */
/* session.c: a login's worker. g4-dm starts one for each try at logging in; it
 * checks the password with PAM and, if g4-dm says go on, opens the session and runs
 * it, then closes it. One process holds the PAM handle from the password to the
 * end, as PAM expects, and it is the session's leader to elogind, so g4-dm itself
 * never lands inside anyone's session.
 *
 *   1. PAM: pam_authenticate and pam_acct_mgmt (an expired account, /etc/nologin,
 *      faillock's lock all stop it here). Root can't log in, nor an account whose
 *      shell isn't in /etc/shells. It tells g4-dm yes or no.
 *   2. g4-dm stops the login window, gives the X server a new cookie, and says go.
 *   3. initgroups, pam_setcred, pam_open_session (pam_elogind registers the session
 *      on seat0 and the X server's terminal, and makes XDG_RUNTIME_DIR).
 *   4. The session's first process: a new process session; setgid, then setuid,
 *      each checked; the person's Xauthority (the new cookie) written as them; its
 *      output to ~/.local/share/g4linux/session.log (the last one kept as .old, and
 *      cut back the same way whenever it passes 4 MB, so a program that never stops
 *      complaining can't fill the disk); then their login shell runs g4-session, so
 *      ~/.profile applies.
 *   5. When that process ends (logging out), the PAM session is closed, then every
 *      process descended from the session that runs as the person is ended (procs.c),
 *      the credentials are deleted and the Xauthority removed. When g4-dm asks instead
 *      (SIGTERM: the Mac is shutting down), the whole session is asked to finish first
 *      (SIGHUP and SIGTERM) and given a moment.
 *
 * The worker becomes the session's "child subreaper" (prctl) only once PAM's session
 * is open: whatever the session starts stays its descendant, however it detaches, but
 * a daemon a PAM module starts (pam_openrc's supervisor for the person's own OpenRC
 * services) isn't the session's, and passes to g4-dm instead, as it would to init. */
#define _GNU_SOURCE
#include "dm.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SESSION_LOG "/.local/share/g4linux/session.log"
#define SESSION_LOG_MAX (4 << 20)
#define SESSION_GRACE_MS 3000      /* for the session's programs to finish when asked */

#ifndef MCL_ONFAULT
#define MCL_ONFAULT 4              /* (Linux 4.4's; older C libraries don't name it) */
#endif

/* The person, from the password file, copied (getpwnam's answer doesn't last). */
typedef struct {
	char name[NAME_MAX_LEN];
	uid_t uid;
	gid_t gid;
	char home[256];
	char shell[256];
} Account;

static char password[256];
static char keychain_pw[256];     /* the same, for the login keychain, until it's handed over */
static int asked;
static bool automatic;
static bool locked_note;          /* PAM said the account is locked (faillock) */

static int wake[2] = {-1, -1};    /* signals, as bytes to poll for */
static volatile sig_atomic_t got_term;
static pid_t leader;              /* the session's first process */
static bool leader_done;
static int leader_status;

/* ---- PAM's questions ---- */

static int converse(int n, const struct pam_message **msg, struct pam_response **resp, void *data)
{
	(void)data;
	if (n <= 0 || n > PAM_MAX_NUM_MSG)
		return PAM_CONV_ERR;
	struct pam_response *r = calloc(n, sizeof *r);
	if (!r)
		return PAM_BUF_ERR;
	for (int i = 0; i < n; i++) {
		char text[200];
		switch (msg[i]->msg_style) {
		case PAM_PROMPT_ECHO_OFF:
			/* The password, once. A second question (a new password, a code)
			 * can't be answered from the login window; nor any at all for the
			 * automatic login. */
			if (automatic || asked++)
				goto fail;
			r[i].resp = strdup(password);
			if (!r[i].resp)
				goto fail;
			break;
		case PAM_ERROR_MSG:
		case PAM_TEXT_INFO:
			plain_text(text, sizeof text, msg[i]->msg ? msg[i]->msg : "");
			say("PAM: %s", text);
			/* pam_faillock: "The account is locked due to 3 failed logins." */
			if (strstr(text, "locked"))
				locked_note = true;
			break;
		default:                /* PAM_PROMPT_ECHO_ON and the rest: nothing to answer with */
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

/* ---- Signals ---- */

static void on_signal(int sig)
{
	int saved = errno;
	if (sig != SIGCHLD)
		got_term = 1;
	if (write(wake[1], "", 1) < 0) {
		/* the pipe is full: there's a wake-up waiting already */
	}
	errno = saved;
}

static void reap(void)
{
	int st;
	pid_t p;
	while ((p = waitpid(-1, &st, WNOHANG)) > 0)
		if (p == leader) {
			leader_done = true;
			leader_status = st;
		}
}

/* Wait for the socket (1), or a signal or ms (0). */
static int wait_for(int fd, int ms)
{
	struct pollfd p[2] = {{wake[0], POLLIN, 0}, {fd, POLLIN, 0}};
	int r = poll(p, fd >= 0 ? 2 : 1, ms);
	if (r > 0 && (p[0].revents & POLLIN)) {
		char junk[64];
		while (read(wake[0], junk, sizeof junk) > 0)
			;
	}
	reap();
	return r > 0 && fd >= 0 && (p[1].revents & (POLLIN | POLLHUP | POLLERR));
}

/* ---- The pieces of a session ---- */

/* Everything but these closes: the worker keeps its socket and the log, and stdio. */
static void close_others(int keep)
{
	DIR *d = opendir("/proc/self/fd");
	if (!d) {
		closefrom(3);
		return;
	}
	int self = dirfd(d), fds[256], n = 0;
	struct dirent *e;
	while ((e = readdir(d)) && n < 256) {
		int fd = atoi(e->d_name);
		if (e->d_name[0] != '.' && fd > 2 && fd != self && fd != keep && fd != log_fd())
			fds[n++] = fd;
	}
	closedir(d);
	for (int i = 0; i < n; i++)
		close(fds[i]);
}

static bool shell_listed(const char *shell)
{
	bool ok = false;
	char *s;
	setusershell();
	while (!ok && (s = getusershell()))
		ok = !strcmp(s, shell);
	endusershell();
	return ok;
}

/* /run/g4linux/basic-session-NAME: Shift was held at the login window, so
 * g4-session starts without the desktop's effects. Only root writes there. */
static void basic_note(const char *name, bool on)
{
	char path[128];
	struct stat st;
	if (mkdir("/run/g4linux", 0755) == 0)
		chmod("/run/g4linux", 0755);
	if (lstat("/run/g4linux", &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != 0)
		return;
	snprintf(path, sizeof path, "/run/g4linux/basic-session-%s", name);
	if (!on) {
		unlink(path);
		return;
	}
	int fd = open(path, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd >= 0) {
		fchmod(fd, 0644);
		close(fd);
	}
}

/* ~/.local/share/g4linux/session.log, the last one kept as session.log.old. Runs as
 * the person, so their own files are all it can touch. */
static void session_log(const Account *a)
{
	static const char *dirs[] = {"/.local", "/.local/share", "/.local/share/g4linux"};
	char path[600], old[620];
	for (size_t i = 0; i < 3; i++) {
		snprintf(path, sizeof path, "%s%s", a->home, dirs[i]);
		mkdir(path, 0700);
	}
	snprintf(path, sizeof path, "%s" SESSION_LOG, a->home);
	snprintf(old, sizeof old, "%s.old", path);
	rename(path, old);
	/* (O_APPEND: so that when it's cut back, everyone writes from its new start) */
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
	dup2(fd, 1);
	dup2(fd, 2);
	if (fd > 2)
		close(fd);
	int in = open("/dev/null", O_RDONLY);
	if (in > 0) {
		dup2(in, 0);
		close(in);
	}
	time_t t = time(NULL);
	char when[64];
	strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", localtime(&t));
	dprintf(2, "G4 Linux session for %s, %s\n", a->name, when);
}

/* A session log past SESSION_LOG_MAX: copied to session.log.old, then emptied (its
 * writers carry on at the new start, as they append). Checked by the worker now and
 * then; done as the person, as it's their file. */
static void session_log_cap(const Account *a)
{
	char path[600], old[620];
	struct stat st;
	snprintf(path, sizeof path, "%s" SESSION_LOG, a->home);
	if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= SESSION_LOG_MAX)
		return;
	pid_t pid = fork_as(a->uid, a->gid);
	if (pid == 0) {
		snprintf(old, sizeof old, "%s.old", path);
		int in = open(path, O_RDWR | O_APPEND | O_NOFOLLOW | O_CLOEXEC);
		int out = open(old, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (in < 0 || out < 0)
			_exit(1);
		char buf[65536];
		ssize_t n;
		while ((n = read(in, buf, sizeof buf)) > 0)
			if (write(out, buf, n) != n)
				_exit(1);
		if (ftruncate(in, 0) == 0)
			dprintf(in, "(The log passed %d MB: what came before is in session.log.old.)\n", SESSION_LOG_MAX >> 20);
		_exit(0);
	}
	if (pid > 0 && !wait_pid(pid, 20000, NULL)) {
		kill(pid, SIGKILL);
		wait_pid(pid, 1000, NULL);
	}
}

/* The session's first process: never returns. */
static void session_child(const Account *a, char **env, const char *xauth, const unsigned char *cookie)
{
	child_defaults();
	setsid();
	/* initgroups was done by the worker (so PAM's modules could add to the groups):
	 * then the group, then the user, each checked, and no way back to root. */
	if (setgid(a->gid) != 0 || getgid() != a->gid || getegid() != a->gid) {
		say("can't set the group for %s: %s", a->name, strerror(errno));
		_exit(126);
	}
	if (setuid(a->uid) != 0 || getuid() != a->uid || geteuid() != a->uid) {
		say("can't become %s: %s", a->name, strerror(errno));
		_exit(126);
	}
	if (setuid(0) == 0 || seteuid(0) == 0) {
		say("could still become root after becoming %s: stopping", a->name);
		_exit(126);
	}
	umask(022);
	if (chdir(a->home) != 0 && chdir("/") != 0)
		_exit(126);
	session_log(a);

	unsigned char entry[128];
	size_t len = xauth_entry(entry, sizeof entry, conf.display, cookie);
	if (!len || !write_file(xauth, entry, len, 0600, (uid_t)-1, (gid_t)-1))
		dprintf(2, "g4-dm: couldn't write %s: %s\n", xauth, strerror(errno));
	explicit_bzero(entry, sizeof entry);
	closefrom(3);

	/* The login shell (argv[0] starting with "-") runs the session. */
	const char *base = strrchr(a->shell, '/');
	char argv0[260], cmd[300];
	snprintf(argv0, sizeof argv0, "-%s", base ? base + 1 : a->shell);
	snprintf(cmd, sizeof cmd, "exec %s", conf.session);
	char *argv[] = {argv0, "-c", cmd, NULL};
	execve(a->shell, argv, env);
	dprintf(2, "g4-dm: couldn't start %s: %s\n", a->shell, strerror(errno));
	_exit(127);
}

/* The login keychain's service (g4linux/keychain, when installed), as the person, with
 * the password typed at login on a pipe at its standard input: never in its arguments or
 * environment. It's written, the pipe closed and this copy zeroed at once. Started before
 * the session so the keys are ready as its programs start; a descendant of this worker,
 * it's ended with the session. Its words go to ~/.local/share/g4linux/keychain.log. At an
 * automatic login there's no password: it starts locked. (On the ways out before this,
 * the copy is zeroed where the login is refused; otherwise it ends with this process,
 * whose memory never reaches swap.) */
static void keychain_start(const Account *a, char **env)
{
	int p[2] = {-1, -1};
	if (access(KEYCHAIND, X_OK) != 0 || pipe2(p, O_CLOEXEC) != 0) {
		explicit_bzero(keychain_pw, sizeof keychain_pw);
		return;
	}
	bool login = keychain_pw[0] != 0;
	pid_t pid = fork();
	if (pid == 0) {
		explicit_bzero(keychain_pw, sizeof keychain_pw);   /* (only the pipe carries it) */
		child_defaults();
		setsid();
		if (setgid(a->gid) != 0 || getgid() != a->gid || getegid() != a->gid ||
		    setuid(a->uid) != 0 || getuid() != a->uid || geteuid() != a->uid ||
		    setuid(0) == 0 || seteuid(0) == 0)
			_exit(126);
		umask(077);
		if (chdir(a->home) != 0 && chdir("/") != 0)
			_exit(126);
		char log[400];
		snprintf(log, sizeof log, "%s/.local/share/g4linux/keychain.log", a->home);
		int fd = open(log, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
		struct stat st;
		if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size > (64 << 10) && ftruncate(fd, 0) != 0) {
			/* (kept as it is) */
		}
		if (fd < 0)
			fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
		if (dup2(p[0], 0) < 0 || fd < 0 || dup2(fd, 1) < 0 || dup2(fd, 2) < 0)
			_exit(126);
		closefrom(3);
		char *argv[] = {"g4-keychaind", login ? "--login" : NULL, NULL};
		execve(KEYCHAIND, argv, env);
		_exit(127);
	}
	close(p[0]);
	if (pid < 0) {
		say("%s: can't start the keychain service: %s", a->name, strerror(errno));
	} else {
		size_t len = strlen(keychain_pw);
		for (size_t off = 0; off < len;) {
			ssize_t w = write(p[1], keychain_pw + off, len - off);
			if (w < 0 && errno == EINTR)
				continue;
			if (w <= 0)
				break;
			off += (size_t)w;
		}
	}
	close(p[1]);
	explicit_bzero(keychain_pw, sizeof keychain_pw);
}

static void send_msg(int sock, const WorkerMsg *m)
{
	if (send(sock, m, sizeof *m, MSG_NOSIGNAL) != (ssize_t)sizeof *m)
		say("couldn't tell g4-dm: %s", strerror(errno));
}

static void __attribute__((noreturn)) worker_main(int sock, Request *req, bool automatic_login)
{
	close_others(sock);
	automatic = automatic_login;

	/* Its own signals, through a pipe, and none blocked: PAM's modules may start
	 * programs, which should get the usual ones. */
	if (pipe2(wake, O_CLOEXEC | O_NONBLOCK) != 0)
		_exit(1);
	struct sigaction sa = {0};
	sa.sa_handler = on_signal;
	sa.sa_flags = SA_RESTART;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGCHLD, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);

	/* The password: kept out of swap, and gone from the copy of g4-dm's memory. PAM
	 * keeps its own copy (PAM_AUTHTOK) in this process until pam_end, at logout, and
	 * nothing outside a module may clear it: so all of this process's memory stays
	 * out of swap (each page as it's first used, so only what it uses: a few
	 * hundred kilobytes). */
	if (mlockall(MCL_CURRENT | MCL_FUTURE | MCL_ONFAULT) != 0) {
		mlock(password, sizeof password);
		mlock(keychain_pw, sizeof keychain_pw);
	}
	snprintf(password, sizeof password, "%s", req->password);
	if (!automatic)
		snprintf(keychain_pw, sizeof keychain_pw, "%s", req->password);
	char name[256];
	snprintf(name, sizeof name, "%s", req->name);
	bool basic = req->basic;
	explicit_bzero(req, sizeof *req);

	/* Who, for the log: a name only if there's such an account (a password typed
	 * into the name field by mistake mustn't end up in it). */
	char shown[NAME_MAX_LEN + 2] = "an unknown name";
	struct passwd *known = getpwnam(name);
	if (known && valid_name(known->pw_name))
		snprintf(shown, sizeof shown, "%s", known->pw_name);

	struct pam_conv conv = {converse, NULL};
	pam_handle_t *h = NULL;
	int rc = pam_start(automatic ? DM_SERVICE_AUTO : DM_SERVICE, name, &conv, &h);
	if (rc != PAM_SUCCESS) {
		say("PAM didn't start: %s", pam_strerror(h, rc));
		explicit_bzero(password, sizeof password);
		explicit_bzero(keychain_pw, sizeof keychain_pw);
		WorkerMsg m = {.kind = MSG_NO};
		send_msg(sock, &m);
		_exit(1);
	}
	char item[64];
	pam_set_item(h, PAM_TTY, conf.display);
#ifdef PAM_XDISPLAY
	pam_set_item(h, PAM_XDISPLAY, conf.display);
#endif
	pam_putenv(h, "XDG_SESSION_TYPE=x11");
	pam_putenv(h, "XDG_SESSION_CLASS=user");
	if (conf.vt > 0) {
		/* The seat and terminal, for elogind: the person at the Mac's own screen. */
		pam_putenv(h, "XDG_SEAT=seat0");
		snprintf(item, sizeof item, "XDG_VTNR=%d", conf.vt);
		pam_putenv(h, item);
	}

	rc = pam_authenticate(h, 0);
	explicit_bzero(password, sizeof password);
	/* Why not, for the login window, when it isn't just a wrong name or password.
	 * Before the password is right it may only say what anyone could see from the
	 * screen anyway (logins are off; too many tries); after, what's wrong with the
	 * account, as login(1) does. */
	char why = 0;
	if (rc != PAM_SUCCESS) {
		if (locked_note)
			why = WHY_LOCKED;
		else if (access("/etc/nologin", F_OK) == 0 || access("/run/nologin", F_OK) == 0)
			why = WHY_NOLOGIN;
	} else {
		rc = pam_acct_mgmt(h, 0);
		if (rc == PAM_NEW_AUTHTOK_REQD || rc == PAM_AUTHTOK_EXPIRED) {
			say("%s: the password has expired; it must be changed on the console (passwd) first", shown);
			why = WHY_PASSWORD_EXPIRED;
		} else if (rc == PAM_ACCT_EXPIRED) {
			why = WHY_ACCOUNT_EXPIRED;
		} else if (rc != PAM_SUCCESS) {
			why = access("/etc/nologin", F_OK) == 0 || access("/run/nologin", F_OK) == 0 ? WHY_NOLOGIN : WHY_DENIED;
		}
	}
	Account a = {0};
	if (rc == PAM_SUCCESS) {
		const void *user = NULL;
		struct passwd *pw = NULL;
		if (pam_get_item(h, PAM_USER, &user) == PAM_SUCCESS && user)
			pw = getpwnam(user);   /* (PAM may have changed the name it goes by) */
		if (!pw || !valid_name(pw->pw_name) || pw->pw_dir[0] != '/' ||
		    strlen(pw->pw_dir) >= sizeof a.home || strlen(pw->pw_shell) >= sizeof a.shell) {
			say("%s: no usable account", shown);
			rc = PAM_USER_UNKNOWN;
		} else {
			snprintf(a.name, sizeof a.name, "%s", pw->pw_name);
			a.uid = pw->pw_uid;
			a.gid = pw->pw_gid;
			snprintf(a.home, sizeof a.home, "%s", pw->pw_dir);
			snprintf(a.shell, sizeof a.shell, "%s", pw->pw_shell[0] ? pw->pw_shell : "/bin/sh");
			if (a.uid == 0) {
				say("root can't log in at the login screen");
				rc = PAM_PERM_DENIED;
				why = WHY_DENIED;
			} else if (!shell_listed(a.shell)) {
				say("%s: the shell %s isn't in /etc/shells", a.name, a.shell);
				rc = PAM_PERM_DENIED;
				why = WHY_DENIED;
			}
		}
	}
	if (rc != PAM_SUCCESS) {
		say("%s: not logged in: %s%s", shown, pam_strerror(h, rc), locked_note ? " (locked for now)" : "");
		explicit_bzero(keychain_pw, sizeof keychain_pw);
		WorkerMsg m = {.kind = MSG_NO, .why = why};
		send_msg(sock, &m);
		pam_end(h, rc);
		_exit(1);
	}
	WorkerMsg yes = {.kind = MSG_YES, .uid = a.uid, .gid = a.gid};
	snprintf(yes.name, sizeof yes.name, "%s", a.name);
	send_msg(sock, &yes);

	/* g4-dm stops the login window and gives X a new cookie, which comes with its go. */
	unsigned char go[1 + COOKIE_LEN];
	mlock(go, sizeof go);
	for (;;) {
		int ready = wait_for(sock, -1);
		if (got_term) {
			pam_end(h, PAM_ABORT);
			_exit(1);
		}
		if (!ready)
			continue;
		ssize_t n = recv(sock, go, sizeof go, 0);
		if (n == (ssize_t)sizeof go && go[0] == MSG_GO)
			break;
		pam_end(h, PAM_ABORT);   /* g4-dm gave up on this login (or went away) */
		_exit(1);
	}

	basic_note(a.name, basic);
	if (initgroups(a.name, a.gid) != 0) {
		say("%s: can't set the groups: %s", a.name, strerror(errno));
		pam_end(h, PAM_SYSTEM_ERR);
		_exit(1);
	}
	rc = pam_setcred(h, PAM_ESTABLISH_CRED);
	if (rc != PAM_SUCCESS) {
		say("%s: pam_setcred: %s", a.name, pam_strerror(h, rc));
		pam_end(h, rc);
		_exit(1);
	}
	rc = pam_open_session(h, 0);
	if (rc != PAM_SUCCESS) {
		say("%s: pam_open_session: %s", a.name, pam_strerror(h, rc));
		pam_setcred(h, PAM_DELETE_CRED);
		pam_end(h, rc);
		_exit(1);
	}

	/* The session's environment: ours, the language, then PAM's (elogind's
	 * XDG_SESSION_ID and XDG_RUNTIME_DIR, pam_env's), which may not change who
	 * this is or where X is. */
	char **env = NULL;
	size_t n = 0;
	env_set(&env, &n, "HOME", a.home);
	env_set(&env, &n, "USER", a.name);
	env_set(&env, &n, "LOGNAME", a.name);
	env_set(&env, &n, "SHELL", a.shell);
	env_set(&env, &n, "PATH", "/usr/local/bin:/usr/bin:/bin");
	env_set(&env, &n, "DISPLAY", conf.display);
	locale_from_files(&env, &n);
	char **pam_env = pam_getenvlist(h);
	static const char *ours[] = {"HOME", "USER", "LOGNAME", "SHELL", "DISPLAY", "XAUTHORITY"};
	for (size_t i = 0; pam_env && pam_env[i]; i++) {
		char *eq = strchr(pam_env[i], '=');
		bool skip = !eq || eq == pam_env[i];
		for (size_t k = 0; !skip && k < sizeof ours / sizeof ours[0]; k++)
			skip = (size_t)(eq - pam_env[i]) == strlen(ours[k]) && !strncmp(pam_env[i], ours[k], eq - pam_env[i]);
		if (!skip) {
			*eq = 0;
			env_set(&env, &n, pam_env[i], eq + 1);
			*eq = '=';
		}
		free(pam_env[i]);
	}
	free(pam_env);

	/* The cookie's file: in XDG_RUNTIME_DIR (theirs alone, gone with the session),
	 * or ~/.Xauthority where there's none. */
	char xauth[300];
	const char *rt = env_get(env, n, "XDG_RUNTIME_DIR");
	struct stat st;
	if (rt && rt[0] == '/' && strlen(rt) < 200 && stat(rt, &st) == 0 && S_ISDIR(st.st_mode) &&
	    st.st_uid == a.uid && !(st.st_mode & 077))
		snprintf(xauth, sizeof xauth, "%s/Xauthority", rt);
	else
		snprintf(xauth, sizeof xauth, "%s/.Xauthority", a.home);
	env_set(&env, &n, "XAUTHORITY", xauth);

	prctl(PR_SET_CHILD_SUBREAPER, 1);
	keychain_start(&a, env);
	leader = fork();
	if (leader == 0)
		session_child(&a, env, xauth, go + 1);
	explicit_bzero(go, sizeof go);
	if (leader < 0) {
		say("%s: can't start the session: %s", a.name, strerror(errno));
	} else {
		const char *id = env_get(env, n, "XDG_SESSION_ID");
		say("%s logged in (session %s)", a.name, id ? id : "unregistered: no elogind");
		WorkerMsg m = {.kind = MSG_STARTED};
		send_msg(sock, &m);
		double started = now();
		while (!leader_done && !got_term) {
			wait_for(-1, 60000);
			session_log_cap(&a);
		}
		if (leader_done) {
			int st2 = leader_status;
			if (WIFEXITED(st2) && WEXITSTATUS(st2) == 0)
				say("%s logged out", a.name);
			else if (WIFEXITED(st2))
				say("%s's session ended with status %d after %.0f seconds (see ~/.local/share/g4linux/session.log)",
				    a.name, WEXITSTATUS(st2), now() - started);
			else
				say("%s's session ended by signal %d", a.name, WTERMSIG(st2));
		} else {
			say("ending %s's session", a.name);
		}
	}

	/* Asked to stop (not a logout): the whole session is asked to finish, and given a
	 * moment, before PAM's session is closed under it. */
	bool told_to_stop = leader > 0 && !leader_done;
	if (told_to_stop) {
		ask_descendants(getpid(), a.uid);
		wait_descendants(getpid(), a.uid, SESSION_GRACE_MS, reap);
	}
	/* PAM's session, then everything the session started that runs as them, still. */
	rc = pam_close_session(h, 0);
	if (rc != PAM_SUCCESS)
		say("%s: pam_close_session: %s", a.name, pam_strerror(h, rc));
	end_descendants(getpid(), a.uid, told_to_stop ? 500 : SESSION_GRACE_MS, reap);
	pam_setcred(h, PAM_DELETE_CRED);
	pam_end(h, PAM_SUCCESS);

	/* Their cookie goes too (removed as them: it's in their folder). */
	pid_t rm = fork_as(a.uid, a.gid);
	if (rm == 0) {
		unlink(xauth);
		_exit(0);
	}
	if (rm > 0)
		wait_pid(rm, 5000, NULL);
	basic_note(a.name, false);
	_exit(0);
}

/* Start a worker for this request; *sock talks to it. Returns its pid, or -1. */
pid_t worker_start(const Request *r, bool automatic_login, int *sock)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0)
		return -1;
	pid_t pid = fork();
	if (pid < 0) {
		close(sv[0]);
		close(sv[1]);
		return -1;
	}
	if (pid == 0) {
		close(sv[0]);
		worker_main(sv[1], (Request *)r, automatic_login);
	}
	close(sv[1]);
	*sock = sv[0];
	return pid;
}
