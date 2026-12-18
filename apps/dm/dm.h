/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-dm: G4 Linux's display manager (main.c says how it fits together). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#define DM_VERSION "1"

/* Where it keeps what it needs while it runs: root's, though the login window may pass
 * through it to its own folder. */
#define RUN_DIR "/run/g4-dm"
#define SERVER_AUTH RUN_DIR "/xserver.auth"        /* the X server's cookie (-auth) */
#define SERVER_PID RUN_DIR "/xserver.pid"          /* ...and its process, while it runs */
#define GREETER_DIR RUN_DIR "/greeter"             /* the login window's home, made afresh */
#define LOCK_FILE RUN_DIR "/lock"                /* held while g4-dm runs: only one at a time */
#define PID_FILE "/run/g4-dm.pid"
#define CONF_FILE "/etc/g4linux/login.conf"
/* The Setup Assistant's one hand-over: a pipe (FIFO) of root's, mode 0600, that it writes
 * the new account's name and password into once, as the login window sends them (greeter.c),
 * so the first session starts at once, as on a Mac after setting up. Read only when g4-dm
 * first starts, removed as it's read; the password is checked with PAM like any other. */
#define HANDOFF "/run/g4-setup-handoff"

/* The PAM services: by password, and the automatic login (no password asked). */
#define DM_SERVICE "g4-dm"
#define DM_SERVICE_AUTO "g4-dm-autologin"

/* The login keychain's service (g4linux/keychain), started at login when it's installed. */
#define KEYCHAIND "/usr/libexec/g4-keychaind"

#define COOKIE_LEN 16
#define NAME_MAX_LEN 64           /* the longest account name taken */

/* ---- Settings: /etc/g4linux/login.conf (util.c) ---- */

typedef struct {
	char autologin[NAME_MAX_LEN];  /* log in to this account when g4-dm starts ("": never) */
	char cursor_theme[64];         /* the login screen's pointer */
	char x_server[256];            /* the X server */
	char x_options[512];           /* more for its command line, split at spaces */
	char display[16];              /* ":0" */
	int vt;                        /* its virtual terminal; 0: none named (Xvfb, in tests) */
	char greeter[256];             /* the login window: g4-login */
	char greeter_user[NAME_MAX_LEN]; /* the account it runs as: g4-greeter */
	char session[256];             /* the desktop: g4-session */
	char restart[256];             /* the login window's Restart */
	char shut_down[256];           /* ...and Shut Down */
	char sleep[256];               /* ...and Sleep: a program, */
	char sleep_arg[32];            /* ...and one word for it ("suspend") */
	char log[256];                 /* g4-dm's log */
} Conf;

extern Conf conf;
void conf_defaults(void);
void conf_load(const char *path);

/* ---- The log (util.c) ---- */

extern bool log_echo;           /* also on standard error (g4-dm -n) */
void log_open(void);
void log_rotate_if_big(void);
int log_fd(void);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* ---- Small things (util.c) ---- */

double now(void);                                       /* seconds, from a clock that only goes forward */
void nap(int ms);
bool random_bytes(unsigned char *buf, size_t len);
size_t xauth_entry(unsigned char *out, size_t size, const char *display, const unsigned char *cookie);
bool write_file(const char *path, const void *data, size_t len, mode_t mode, uid_t owner, gid_t group);
void child_defaults(void);                              /* in a new child: signals as a program expects them */
void plain_text(char *out, size_t size, const char *in); /* only printable ASCII, for the log */
bool valid_name(const char *name);                      /* an account name we'd use in a path */
void locale_from_files(char ***env, size_t *n);
void env_set(char ***env, size_t *n, const char *key, const char *value);
const char *env_get(char **env, size_t n, const char *key);

/* ---- Processes (procs.c) ---- */

int signal_descendants(pid_t root, uid_t uid, int sig);
void ask_descendants(pid_t root, uid_t uid);
bool wait_descendants(pid_t root, uid_t uid, int grace_ms, void (*reap)(void));
void end_descendants(pid_t root, uid_t uid, int grace_ms, void (*reap)(void));
pid_t fork_as(uid_t uid, gid_t gid);
void kill_all_of(uid_t uid, gid_t gid);
void empty_dir_as(const char *dir, uid_t uid, gid_t gid);
bool wait_pid(pid_t pid, int ms, int *status);

/* ---- The login window's messages (greeter.c) ---- */

typedef struct {
	char name[256];
	char password[256];
	int action;                     /* ACT_LOGIN, ACT_RESTART or ACT_SHUT_DOWN */
	bool basic;                     /* Shift was held: a basic session */
} Request;

enum { ACT_LOGIN = 0, ACT_RESTART = 2, ACT_SHUT_DOWN = 3, ACT_SLEEP = 5 };

int greeter_parse(const unsigned char *buf, size_t len, Request *r);

/* ---- The session (session.c) ---- */

/* Messages from the session's worker to g4-dm, each one packet. */
enum { MSG_YES = 'Y', MSG_NO = 'N', MSG_STARTED = 'S' };
/* ...and from g4-dm to it: go on (with the new cookie). */
enum { MSG_GO = 'G' };

/* Why a login was refused, when it wasn't simply a wrong name or password. g4-dm
 * passes it on to the login window (a byte on its socket, then SIGUSR2), which says
 * so. The last three come only after the right password. */
enum {
	WHY_LOCKED = 'L',               /* faillock: too many wrong passwords, for a while */
	WHY_NOLOGIN = 'N',              /* /etc/nologin or /run/nologin: no logins for now */
	WHY_PASSWORD_EXPIRED = 'E',     /* it must be changed first (passwd, at the console) */
	WHY_ACCOUNT_EXPIRED = 'X',
	WHY_DENIED = 'D',               /* root, a shell not in /etc/shells, pam_access, pam_time */
};

typedef struct {
	char kind;
	char why;                       /* MSG_NO: a WHY_ reason, or 0 (wrong name or password) */
	uid_t uid;                      /* MSG_YES: who it is */
	gid_t gid;
	char name[NAME_MAX_LEN];
} WorkerMsg;

pid_t worker_start(const Request *r, bool automatic, int *sock);
