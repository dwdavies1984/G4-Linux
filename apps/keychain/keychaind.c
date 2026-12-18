/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-keychaind: the session's login keychain (docs/park/keychain.md).
 *
 *   g4-keychaind --login    at login, from g4-dm: the login password on standard input
 *                           (a pipe g4-dm writes and closes); the keychain unlocked with it,
 *                           or made with it if there's none yet
 *   g4-keychaind            locked until a program sends the password (automatic login)
 *
 * One per session, running as the person. It alone opens ~/.local/share/g4linux/keychain.db
 * and holds the master key: in locked memory, zeroed on lock, SIGTERM and exit; no core
 * dump, and no ptrace by the person's other programs (PR_SET_DUMPABLE 0). Programs ask it on
 * $XDG_RUNTIME_DIR/g4-keychain (SOCK_SEQPACKET, 0600), and each connection's uid must be
 * its own (SO_PEERCRED). It never writes a secret or a password to its log.
 *
 * A request is one packet of NUL-ended fields, a verb then its arguments; the answer is
 * "ok" and its fields, or "err" and a word: locked, wrong, notfound, mismatch, none, bad.
 *   status                              -> none | locked | unlocked | mismatch
 *   unlock PASSWORD                     (makes the keychain if there's none)
 *   lock
 *   list [KIND]                         -> id kind service account label modified, per row
 *   get KIND SERVICE ACCOUNT            -> secret
 *   getid ID                            -> kind service account label secret
 *   set KIND SERVICE ACCOUNT LABEL SECRET -> id
 *   delete KIND SERVICE ACCOUNT | deleteid ID
 *   passwd OLD NEW                      the master key re-wrapped (System Settings)
 *   update OLD                          mismatch: re-wrapped with this login's password
 *   reset                               mismatch: a new keychain, the old file kept aside
 */
#define _GNU_SOURCE
#include "kc.h"

#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define PACKET_MAX 32768
#define CLIENTS_MAX 32
#define NAME_MAX_LEN 1024

typedef enum { ST_NONE, ST_LOCKED, ST_UNLOCKED, ST_MISMATCH } State;
static const char *STATE_WORD[] = {"none", "locked", "unlocked", "mismatch"};

/* Everything that holds a key, a password or a secret: locked in memory (only these: the
 * whole process isn't, since scrypt's 8 to 32 MiB would pass the usual memlock limit). */
static unsigned char master[KC_KEY];
static char login_pw[KC_PW_MAX + 1];      /* kept only while the keychain's password differs */
static unsigned char req[PACKET_MAX], rep[PACKET_MAX];
static unsigned char sealed[KC_SEALED(KC_SECRET_MAX) + 64], plain[KC_SECRET_MAX + 64];

static State state;
static sqlite3 *db;
static char *db_path;
static volatile sig_atomic_t stop;

static void say(const char *fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	fputs("g4-keychaind: ", stderr);
	vfprintf(stderr, fmt, a);
	fputc('\n', stderr);
	va_end(a);
}

static void forget_master(void)
{
	kc_wipe(master, sizeof master);
	kc_wipe(login_pw, sizeof login_pw);
}

/* ---- The master key and its wrapping ---- */

static const char MASTER_AAD[] = "g4kc1 master";

/* The master key sealed with a key from this password: new salt, N tuned here. */
static int wrap_master(const char *pw)
{
	unsigned char salt[KC_SALT], kek[KC_KEY], wrapped[KC_SEALED(KC_KEY)];
	uint64_t n = kc_scrypt_tune(0.5);
	int ok = kc_random(salt, sizeof salt) == 0 &&
		 kc_scrypt(pw, strlen(pw), salt, sizeof salt, n, KC_SCRYPT_R, KC_SCRYPT_P, kek) == 0 &&
		 kc_seal(kek, MASTER_AAD, sizeof MASTER_AAD - 1, master, KC_KEY, wrapped) == (ssize_t)sizeof wrapped;
	kc_wipe(kek, sizeof kek);
	if (!ok)
		return -1;
	/* all of it or none: a crash mid-way mustn't leave a salt that doesn't match */
	ok = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK &&
	     kc_meta_set_int(db, "version", 1) == 0 && kc_meta_set(db, "kdf", "scrypt", 6) == 0 &&
	     kc_meta_set(db, "salt", salt, sizeof salt) == 0 && kc_meta_set_int(db, "n", (sqlite3_int64)n) == 0 &&
	     kc_meta_set_int(db, "r", KC_SCRYPT_R) == 0 && kc_meta_set_int(db, "p", KC_SCRYPT_P) == 0 &&
	     kc_meta_set(db, "wrapped", wrapped, sizeof wrapped) == 0 &&
	     sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
	if (!ok)
		sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
	return ok ? 0 : -1;
}

/* The master key unwrapped with this password into `into`: 0, or -1 (a wrong password). */
static int unwrap_master(const char *pw, unsigned char into[KC_KEY])
{
	unsigned char salt[KC_SALT], kek[KC_KEY], wrapped[KC_SEALED(KC_KEY)];
	size_t sl = 0, wl = 0;
	sqlite3_int64 n = 0, r = 0, p = 0;
	if (kc_meta_get(db, "salt", salt, sizeof salt, &sl) != 0 || sl != sizeof salt ||
	    kc_meta_get(db, "wrapped", wrapped, sizeof wrapped, &wl) != 0 || wl != sizeof wrapped ||
	    kc_meta_int(db, "n", &n) != 0 || kc_meta_int(db, "r", &r) != 0 || kc_meta_int(db, "p", &p) != 0 ||
	    n < 2 || n > (1 << 20) || r < 1 || r > 32 || p < 1 || p > 16)
		return -1;
	int ok = kc_scrypt(pw, strlen(pw), salt, sizeof salt, (uint64_t)n, (uint32_t)r, (uint32_t)p, kek) == 0 &&
		 kc_open(kek, MASTER_AAD, sizeof MASTER_AAD - 1, wrapped, wl, into) == KC_KEY;
	kc_wipe(kek, sizeof kek);
	return ok ? 0 : -1;
}

static bool have_keychain(void)
{
	unsigned char w[KC_SEALED(KC_KEY)];
	size_t wl = 0;
	return kc_meta_get(db, "wrapped", w, sizeof w, &wl) == 0 && wl == sizeof w;
}

static int make_keychain(const char *pw)
{
	if (kc_random(master, sizeof master) != 0 || wrap_master(pw) != 0) {
		kc_wipe(master, sizeof master);
		return -1;
	}
	say("a new keychain, %s", db_path);
	return 0;
}

/* ---- Moving the old password files in (once, at the first unlock) ---- */

/* Overwritten with zeros, written out, then removed. (Best effort: a journal or flash
 * may still hold the old blocks.) */
static void shred(const char *path)
{
	int fd = open(path, O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd >= 0) {
		struct stat st;
		if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
			static const char zero[4096];
			for (off_t left = st.st_size; left > 0;) {
				ssize_t w = write(fd, zero, left > (off_t)sizeof zero ? sizeof zero : (size_t)left);
				if (w <= 0)
					break;
				left -= w;
			}
			fsync(fd);
		}
		close(fd);
	}
	unlink(path);
}

static int put_secret(const char *kind, const char *service, const char *account, const char *label,
		      const char *secret, size_t len, sqlite3_int64 *id)
{
	char aad[3 * NAME_MAX_LEN + 16];
	size_t al = kc_item_aad(kind, service, account, aad, sizeof aad);
	if (!al || len > KC_SECRET_MAX)
		return -1;
	ssize_t sl = kc_seal(master, aad, al, secret, len, sealed);
	sqlite3_int64 got = sl > 0 ? kc_item_put(db, kind, service, account, label, sealed, (size_t)sl) : -1;
	kc_wipe(sealed, sizeof sealed);
	if (id)
		*id = got;
	return got >= 0 ? 0 : -1;
}

/* Mail's ~/.local/share/g4linux/mail/passwords: "id<TAB>base64" lines. */
static int migrate_mail(const char *path, int *count)
{
	char *data = NULL;
	gsize n = 0;
	if (!g_file_get_contents(path, &data, &n, NULL))
		return g_file_test(path, G_FILE_TEST_EXISTS) ? -1 : 0;
	int bad = 0;
	char **lines = g_strsplit(data, "\n", -1);
	for (int i = 0; lines[i]; i++) {
		char *tab = strchr(lines[i], '\t');
		if (!tab)
			continue;
		*tab = 0;
		gsize bl = 0;
		guchar *pw = g_base64_decode(tab + 1, &bl);
		if (!*lines[i] || !pw || put_secret("mail", lines[i], "", "Mail account", (const char *)pw, bl, NULL) != 0)
			bad++;
		else
			(*count)++;
		if (pw)
			kc_wipe(pw, bl);
		g_free(pw);
		kc_wipe(tab + 1, strlen(tab + 1));
	}
	g_strfreev(lines);
	kc_wipe(data, n);
	g_free(data);
	return bad ? -1 : 1;
}

/* Calendar and Contacts' ~/.config/g4linux/account-passwords: [Passwords] id=password. */
static int migrate_accounts(const char *path, int *count)
{
	GKeyFile *k = g_key_file_new();
	if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL)) {
		g_key_file_free(k);
		return g_file_test(path, G_FILE_TEST_EXISTS) ? -1 : 0;
	}
	int bad = 0;
	gsize nk = 0;
	char **keys = g_key_file_get_keys(k, "Passwords", &nk, NULL);
	for (gsize i = 0; keys && i < nk; i++) {
		char *pw = g_key_file_get_string(k, "Passwords", keys[i], NULL);
		if (!pw || put_secret("account", keys[i], "", "Calendar and Contacts account", pw, strlen(pw), NULL) != 0)
			bad++;
		else
			(*count)++;
		if (pw)
			kc_wipe(pw, strlen(pw));
		g_free(pw);
	}
	g_strfreev(keys);
	g_key_file_free(k);
	return bad ? -1 : 1;
}

static void migrate(void)
{
	sqlite3_int64 done = 0;
	if (kc_meta_int(db, "migrated", &done) == 0 && done)
		return;
	g_autofree char *mail = g_build_filename(g_get_user_data_dir(), "g4linux", "mail", "passwords", NULL);
	g_autofree char *dav = g_build_filename(g_get_user_config_dir(), "g4linux", "account-passwords", NULL);
	int nm = 0, na = 0;
	int m = migrate_mail(mail, &nm), a = migrate_accounts(dav, &na);
	/* each old file goes only once all of it is in; if anything wasn't, it's tried again next time */
	if (m > 0)
		shred(mail);
	if (a > 0)
		shred(dav);
	if (m >= 0 && a >= 0)
		kc_meta_set_int(db, "migrated", 1);
	if (nm || na || m < 0 || a < 0)
		say("moved in %d from Mail, %d from Calendar and Contacts%s", nm, na,
		    m < 0 || a < 0 ? " (some couldn't be: their file is kept, to try again)" : "");
}

/* ---- Unlocking ---- */

static void unlocked(void)
{
	state = ST_UNLOCKED;
	kc_wipe(login_pw, sizeof login_pw);
	migrate();
}

/* With a password: unlocked (or made), or mismatch (kept for update/reset). */
static void login_with(const char *pw)
{
	if (!have_keychain()) {
		if (make_keychain(pw) == 0)
			unlocked();
		return;
	}
	if (unwrap_master(pw, master) == 0) {
		unlocked();
		say("unlocked at login");
	} else {
		state = ST_MISMATCH;
		snprintf(login_pw, sizeof login_pw, "%s", pw);
		say("the keychain's password isn't the login password: it waits to be updated or made anew");
	}
}

/* ---- Requests ---- */

static size_t reply_len;

static void reply_start(const char *word)
{
	reply_len = 0;
	size_t l = strlen(word) + 1;
	memcpy(rep, word, l);
	reply_len = l;
}

static void reply_add(const void *s, size_t n)
{
	if (reply_len + n + 1 > sizeof rep) {
		reply_len = sizeof rep + 1;   /* (too long: answered as "bad") */
		return;
	}
	memcpy(rep + reply_len, s, n);
	rep[reply_len + n] = 0;
	reply_len += n + 1;
}

static void reply_str(const char *s) { reply_add(s, strlen(s)); }

static void reply_int(long long v)
{
	char b[32];
	int n = snprintf(b, sizeof b, "%lld", v);
	reply_add(b, (size_t)n);
}

static void reply_err(const char *word)
{
	reply_start("err");
	reply_str(word);
}

static void list_row(const KcRow *row, void *data)
{
	(void)data;
	reply_int(row->id);
	reply_str(row->kind);
	reply_str(row->service);
	reply_str(row->account);
	reply_str(row->label);
	reply_int(row->modified);
}

static bool names_ok(const char *kind, const char *service, const char *account)
{
	return *kind && strlen(kind) < 32 && strlen(service) < NAME_MAX_LEN && strlen(account) < NAME_MAX_LEN;
}

static void handle(char **a, int n)
{
	const char *v = a[0];
	if (!strcmp(v, "status") && n == 1) {
		reply_start("ok");
		reply_str(STATE_WORD[state]);
	} else if (!strcmp(v, "unlock") && n == 2) {
		if (state == ST_UNLOCKED) {
			reply_start("ok");
		} else if (state == ST_NONE) {
			if (make_keychain(a[1]) == 0) {
				unlocked();
				reply_start("ok");
			} else {
				reply_err("bad");
			}
		} else if (unwrap_master(a[1], master) == 0) {
			unlocked();
			say("unlocked");
			reply_start("ok");
		} else {
			say("a wrong password to unlock");
			sleep(1);
			reply_err("wrong");
		}
	} else if (!strcmp(v, "lock") && n == 1) {
		if (state == ST_UNLOCKED) {
			forget_master();
			state = ST_LOCKED;
			say("locked");
		}
		reply_start("ok");
	} else if (!strcmp(v, "list") && n <= 2) {
		reply_start("ok");
		kc_item_list(db, n == 2 ? a[1] : NULL, list_row, NULL);
	} else if (!strcmp(v, "get") && n == 4) {
		size_t sl = 0;
		char aad[3 * NAME_MAX_LEN + 16];
		size_t al = names_ok(a[1], a[2], a[3]) ? kc_item_aad(a[1], a[2], a[3], aad, sizeof aad) : 0;
		if (state != ST_UNLOCKED) {
			reply_err(state == ST_MISMATCH ? "mismatch" : "locked");
		} else if (!al || kc_item_secret(db, a[1], a[2], a[3], sealed, sizeof sealed, &sl) != 0) {
			reply_err("notfound");
		} else {
			ssize_t pl = kc_open(master, aad, al, sealed, sl, plain);
			if (pl < 0) {
				say("a secret that doesn't open (changed outside the keychain?)");
				reply_err("bad");
			} else {
				reply_start("ok");
				reply_add(plain, (size_t)pl);
			}
		}
	} else if (!strcmp(v, "getid") && n == 2) {
		KcRow row = {0};
		size_t sl = 0;
		if (state != ST_UNLOCKED) {
			reply_err(state == ST_MISMATCH ? "mismatch" : "locked");
		} else if (kc_item_by_id(db, strtoll(a[1], NULL, 10), &row, sealed, sizeof sealed, &sl) != 0) {
			reply_err("notfound");
		} else {
			char aad[3 * NAME_MAX_LEN + 16];
			size_t al = kc_item_aad(row.kind, row.service, row.account, aad, sizeof aad);
			ssize_t pl = al ? kc_open(master, aad, al, sealed, sl, plain) : -1;
			if (pl < 0) {
				reply_err("bad");
			} else {
				reply_start("ok");
				reply_str(row.kind);
				reply_str(row.service);
				reply_str(row.account);
				reply_str(row.label);
				reply_add(plain, (size_t)pl);
			}
			kc_row_free(&row);
		}
	} else if (!strcmp(v, "set") && n == 6) {
		sqlite3_int64 id = -1;
		if (state != ST_UNLOCKED)
			reply_err(state == ST_MISMATCH ? "mismatch" : "locked");
		else if (!names_ok(a[1], a[2], a[3]) || put_secret(a[1], a[2], a[3], a[4], a[5], strlen(a[5]), &id) != 0)
			reply_err("bad");
		else {
			reply_start("ok");
			reply_int(id);
		}
	} else if (!strcmp(v, "delete") && n == 4) {
		if (kc_item_delete(db, a[1], a[2], a[3]) == 0)
			reply_start("ok");
		else
			reply_err("notfound");
	} else if (!strcmp(v, "deleteid") && n == 2) {
		if (kc_item_delete_id(db, strtoll(a[1], NULL, 10)) == 0)
			reply_start("ok");
		else
			reply_err("notfound");
	} else if (!strcmp(v, "passwd") && n == 3) {
		unsigned char check[KC_KEY];
		if (state == ST_NONE) {
			reply_err("none");
		} else if (unwrap_master(a[1], check) != 0) {
			sleep(1);
			reply_err("wrong");
		} else {
			/* the master key itself is the same: only its wrapping changes */
			memcpy(master, check, sizeof master);
			if (wrap_master(a[2]) == 0) {
				say("the keychain's password changed");
				if (state != ST_UNLOCKED)
					unlocked();
				reply_start("ok");
			} else {
				reply_err("bad");
			}
		}
		kc_wipe(check, sizeof check);
		if (state != ST_UNLOCKED)
			kc_wipe(master, sizeof master);
	} else if (!strcmp(v, "update") && n == 2) {
		if (state != ST_MISMATCH) {
			reply_err("bad");
		} else if (unwrap_master(a[1], master) != 0) {
			sleep(1);
			reply_err("wrong");
		} else if (wrap_master(login_pw) != 0) {
			kc_wipe(master, sizeof master);
			reply_err("bad");
		} else {
			say("the keychain's password updated to the login password");
			unlocked();
			reply_start("ok");
		}
	} else if (!strcmp(v, "reset") && n == 1) {
		if (state != ST_MISMATCH) {
			reply_err("bad");
		} else {
			/* the old file kept aside, as the Mac keeps login_renamed_1.keychain */
			char stamp[32];
			time_t t = time(NULL);
			strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", localtime(&t));
			g_autofree char *dir = g_path_get_dirname(db_path);
			g_autofree char *aside = g_strdup_printf("%s/keychain-renamed-%s.db", dir, stamp);
			sqlite3_close(db);
			db = NULL;
			if (rename(db_path, aside) != 0 || !(db = kc_store_open(db_path)) || make_keychain(login_pw) != 0) {
				say("couldn't make a new keychain: %s", strerror(errno));
				if (!db)
					db = kc_store_open(db_path);
				reply_err("bad");
			} else {
				say("a new keychain; the old one is kept as %s", aside);
				unlocked();
				reply_start("ok");
			}
		}
	} else {
		reply_err("bad");
	}
	if (reply_len > sizeof rep)
		reply_err("bad");
}

/* One packet: its fields (NUL-ended) into a[], then handled. */
static void serve(int fd)
{
	ssize_t n = recv(fd, req, sizeof req, 0);
	if (n <= 0)
		return;
	char *a[8];
	int k = 0;
	if (req[n - 1] == 0) {
		for (ssize_t i = 0; i < n && k < 8;) {
			a[k++] = (char *)req + i;
			i += (ssize_t)strlen((char *)req + i) + 1;
		}
	}
	if (k == 0)
		reply_err("bad");
	else
		handle(a, k);
	send(fd, rep, reply_len, MSG_NOSIGNAL);
	kc_wipe(req, (size_t)n);
	kc_wipe(rep, reply_len);
	kc_wipe(plain, sizeof plain);
}

/* ---- The socket ---- */

static int listen_on(const char *path)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	if (strlen(path) >= sizeof sa.sun_path)
		return -1;
	strcpy(sa.sun_path, path);
	/* one service: if another answers there, this one isn't needed */
	int probe = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (probe >= 0 && connect(probe, (struct sockaddr *)&sa, sizeof sa) == 0) {
		close(probe);
		say("another keychain service is running");
		return -2;
	}
	if (probe >= 0)
		close(probe);
	unlink(path);
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	mode_t old = umask(077);
	int ok = fd >= 0 && bind(fd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(fd, 8) == 0;
	umask(old);
	if (!ok) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	chmod(path, 0600);
	return fd;
}

static bool peer_is_me(int fd)
{
	struct ucred cr;
	socklen_t l = sizeof cr;
	return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &l) == 0 && cr.uid == getuid();
}

static void on_signal(int s)
{
	(void)s;
	stop = 1;
}

int main(int argc, char **argv)
{
	bool login = argc > 1 && !strcmp(argv[1], "--login");
	if (argc > 2 || (argc == 2 && !login)) {
		fprintf(stderr, "usage: g4-keychaind [--login]   (the password on standard input)\n");
		return 2;
	}
	/* no core dumps, no ptrace by the person's other programs; the secrets' memory locked */
	prctl(PR_SET_DUMPABLE, 0);
	struct rlimit none = {0, 0};
	setrlimit(RLIMIT_CORE, &none);
	void *locked[][2] = {{master, (void *)sizeof master}, {login_pw, (void *)sizeof login_pw},
			     {req, (void *)sizeof req}, {rep, (void *)sizeof rep},
			     {sealed, (void *)sizeof sealed}, {plain, (void *)sizeof plain}};
	for (size_t i = 0; i < sizeof locked / sizeof locked[0]; i++)
		if (mlock(locked[i][0], (size_t)locked[i][1]) != 0)
			say("couldn't lock memory (%s): secrets could reach swap", strerror(errno));

	struct sigaction sa = {.sa_handler = on_signal};   /* (no SA_RESTART: poll wakes) */
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	/* the login password first, so it's out of the pipe at once */
	char pw[KC_PW_MAX + 2];
	size_t pl = 0;
	mlock(pw, sizeof pw);
	if (login) {
		for (ssize_t r; pl < sizeof pw - 1 && (r = read(0, pw + pl, sizeof pw - 1 - pl)) != 0;) {
			if (r < 0) {
				if (errno == EINTR)
					continue;
				break;
			}
			pl += (size_t)r;
		}
		int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
		if (devnull >= 0) {
			dup2(devnull, 0);
			close(devnull);
		}
	}
	pw[pl] = 0;
	if (pl > KC_PW_MAX || strlen(pw) != pl) {   /* too long, or a NUL in it: not a password */
		kc_wipe(pw, sizeof pw);
		pl = 0;
	}

	const char *rt = getenv("XDG_RUNTIME_DIR");
	struct stat st;
	if (!rt || rt[0] != '/' || stat(rt, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077)) {
		say("no private XDG_RUNTIME_DIR: not started");
		kc_wipe(pw, sizeof pw);
		return 1;
	}
	g_autofree char *dir = g_build_filename(g_get_user_data_dir(), "g4linux", NULL);
	g_mkdir_with_parents(dir, 0700);
	g_chmod(dir, 0700);
	db_path = g_build_filename(dir, "keychain.db", NULL);
	db = kc_store_open(db_path);
	if (!db) {
		say("can't open %s", db_path);
		kc_wipe(pw, sizeof pw);
		return 1;
	}
	g_autofree char *sock_path = g_build_filename(rt, "g4-keychain", NULL);
	int lfd = listen_on(sock_path);
	if (lfd < 0) {
		kc_wipe(pw, sizeof pw);
		return lfd == -2 ? 0 : 1;
	}

	state = have_keychain() ? ST_LOCKED : ST_NONE;
	if (pl)
		login_with(pw);
	kc_wipe(pw, sizeof pw);
	say("ready (%s)", STATE_WORD[state]);

	struct pollfd p[CLIENTS_MAX + 1];
	int np = 1;
	p[0] = (struct pollfd){.fd = lfd, .events = POLLIN};
	while (!stop) {
		if (poll(p, (nfds_t)np, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		for (int i = np - 1; i >= 1; i--) {
			if (p[i].revents & POLLIN)
				serve(p[i].fd);
			if (p[i].revents & (POLLHUP | POLLERR | POLLNVAL)) {
				close(p[i].fd);
				p[i] = p[--np];
			}
		}
		if (p[0].revents & POLLIN) {
			int c = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
			if (c >= 0 && !peer_is_me(c)) {
				say("refused a connection from another user");
				close(c);
			} else if (c >= 0 && np > CLIENTS_MAX) {
				close(c);   /* (too many at once: it may ask again) */
			} else if (c >= 0) {
				p[np++] = (struct pollfd){.fd = c, .events = POLLIN};
			}
		}
	}
	forget_master();
	sqlite3_close(db);
	unlink(sock_path);
	say("stopped (keys forgotten)");
	return 0;
}
