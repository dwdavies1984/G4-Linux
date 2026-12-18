/* SPDX-License-Identifier: GPL-2.0-or-later */
/* kc-client.c: the keychain's client (kc-client.h). One connection per question, to
 * $XDG_RUNTIME_DIR/g4-keychain; each packet's fields end with NUL. What carried a secret
 * is cleared before it's let go. */
#define _GNU_SOURCE
#include "kc-client.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#define KC_PACKET_MAX 32768

static void wipe(void *p, size_t n)
{
	if (p && n)
		explicit_bzero(p, n);
}

void kc_free_secret(char *s)
{
	if (s) {
		wipe(s, strlen(s));
		free(s);
	}
}

static int dial(void)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	const char *rt = getenv("XDG_RUNTIME_DIR");
	char fallback[64];
	if (!rt || rt[0] != '/') {
		snprintf(fallback, sizeof fallback, "/run/user/%u", (unsigned)getuid());
		rt = fallback;
	}
	if ((size_t)snprintf(sa.sun_path, sizeof sa.sun_path, "%s/g4-keychain", rt) >= sizeof sa.sun_path)
		return -1;
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	/* unlocking takes scrypt's half second or so, and a second more after a wrong password */
	struct timeval tv = {30, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static int code(const char *word)
{
	static const struct { const char *w; int c; } words[] = {
		{"locked", KC_LOCKED}, {"notfound", KC_NOTFOUND}, {"wrong", KC_WRONG},
		{"mismatch", KC_MISMATCH}, {"none", KC_NONE},
	};
	for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
		if (!strcmp(word, words[i].w))
			return words[i].c;
	return KC_FAIL;
}

/* Asks: fields (NULL-ended) out; the answer's fields after "ok" into *rep (n of them,
 * pointing into buf). Returns KC_OK or an error. buf is the caller's to clear. */
static int ask(const char *const *fields, char *buf, size_t size, char ***rep, int *n)
{
	size_t len = 0;
	for (int i = 0; fields[i]; i++)
		len += strlen(fields[i]) + 1;
	if (len > KC_PACKET_MAX)
		return KC_FAIL;
	char *out = malloc(len ? len : 1);
	if (!out)
		return KC_FAIL;
	size_t at = 0;
	for (int i = 0; fields[i]; i++) {
		size_t l = strlen(fields[i]) + 1;
		memcpy(out + at, fields[i], l);
		at += l;
	}
	int fd = dial();
	if (fd < 0) {
		wipe(out, len);
		free(out);
		return KC_NOSERVICE;
	}
	ssize_t s = send(fd, out, len, MSG_NOSIGNAL);
	wipe(out, len);
	free(out);
	ssize_t got = s == (ssize_t)len ? recv(fd, buf, size - 1, 0) : -1;
	close(fd);
	if (got <= 0)   /* (refused, gone, or timed out) */
		return KC_NOSERVICE;
	buf[got] = 0;
	/* fields: count, then point at each */
	int k = 0;
	for (ssize_t i = 0; i < got; i += (ssize_t)strlen(buf + i) + 1)
		k++;
	char **f = calloc((size_t)k + 1, sizeof *f);
	if (!f)
		return KC_FAIL;
	k = 0;
	for (ssize_t i = 0; i < got; i += (ssize_t)strlen(buf + i) + 1)
		f[k++] = buf + i;
	if (strcmp(f[0], "ok") != 0) {
		int c = k > 1 ? code(f[1]) : KC_FAIL;
		free(f);
		return c;
	}
	*rep = f;
	*n = k;
	return KC_OK;
}

/* A question whose answer is just ok or an error. */
static int simple(const char *const *fields)
{
	char buf[256];
	char **f = NULL;
	int n = 0, r = ask(fields, buf, sizeof buf, &f, &n);
	free(f);
	return r;
}

int kc_state(void)
{
	char buf[256];
	char **f = NULL;
	int n = 0;
	const char *q[] = {"status", NULL};
	int r = ask(q, buf, sizeof buf, &f, &n);
	if (r != KC_OK)
		return r == KC_NOSERVICE ? KC_NOSERVICE : KC_FAIL;
	static const char *words[] = {"none", "locked", "unlocked", "mismatch"};
	int st = KC_FAIL;
	for (int i = 0; n > 1 && i < 4; i++)
		if (!strcmp(f[1], words[i]))
			st = i;
	free(f);
	return st;
}

int kc_unlock(const char *password)
{
	const char *q[] = {"unlock", password, NULL};
	return simple(q);
}

int kc_lock(void)
{
	const char *q[] = {"lock", NULL};
	return simple(q);
}

static char *secret_from(const char *const *q, int field, int *result)
{
	char *buf = malloc(KC_PACKET_MAX + 1);
	char **f = NULL;
	int n = 0, r = buf ? ask(q, buf, KC_PACKET_MAX + 1, &f, &n) : KC_FAIL;
	char *s = NULL;
	if (r == KC_OK && n > field)
		s = strdup(f[field]);
	else if (r == KC_OK)
		r = KC_FAIL;
	free(f);
	if (buf) {
		wipe(buf, KC_PACKET_MAX + 1);
		free(buf);
	}
	if (result)
		*result = s ? KC_OK : r;
	return s;
}

char *kc_get(const char *kind, const char *service, const char *account, int *result)
{
	const char *q[] = {"get", kind, service, account ? account : "", NULL};
	return secret_from(q, 1, result);
}

char *kc_get_id(long long id, int *result)
{
	char b[32];
	snprintf(b, sizeof b, "%lld", id);
	const char *q[] = {"getid", b, NULL};
	return secret_from(q, 5, result);
}

int kc_set(const char *kind, const char *service, const char *account, const char *label, const char *secret)
{
	const char *q[] = {"set", kind, service, account ? account : "", label ? label : "", secret, NULL};
	return simple(q);
}

int kc_delete(const char *kind, const char *service, const char *account)
{
	const char *q[] = {"delete", kind, service, account ? account : "", NULL};
	return simple(q);
}

int kc_delete_id(long long id)
{
	char b[32];
	snprintf(b, sizeof b, "%lld", id);
	const char *q[] = {"deleteid", b, NULL};
	return simple(q);
}

int kc_passwd(const char *old_password, const char *new_password)
{
	const char *q[] = {"passwd", old_password, new_password, NULL};
	return simple(q);
}

int kc_update(const char *old_password)
{
	const char *q[] = {"update", old_password, NULL};
	return simple(q);
}

int kc_reset(void)
{
	const char *q[] = {"reset", NULL};
	return simple(q);
}

int kc_list(const char *kind, KcItem **items, size_t *count)
{
	char *buf = malloc(KC_PACKET_MAX + 1);
	char **f = NULL;
	int n = 0;
	const char *q[] = {"list", kind, NULL};
	int r = buf ? ask(q, buf, KC_PACKET_MAX + 1, &f, &n) : KC_FAIL;
	*items = NULL;
	*count = 0;
	if (r == KC_OK) {
		size_t rows = (size_t)(n - 1) / 6;
		KcItem *it = calloc(rows ? rows : 1, sizeof *it);
		for (size_t i = 0; it && i < rows; i++) {
			char **g = f + 1 + i * 6;
			it[i].id = strtoll(g[0], NULL, 10);
			it[i].kind = strdup(g[1]);
			it[i].service = strdup(g[2]);
			it[i].account = strdup(g[3]);
			it[i].label = strdup(g[4]);
			it[i].modified = strtoll(g[5], NULL, 10);
		}
		*items = it;
		*count = it ? rows : 0;
		r = it ? KC_OK : KC_FAIL;
	}
	free(f);
	free(buf);
	return r;
}

void kc_items_free(KcItem *items, size_t n)
{
	for (size_t i = 0; items && i < n; i++) {
		free(items[i].kind);
		free(items[i].service);
		free(items[i].account);
		free(items[i].label);
	}
	free(items);
}

const char *kc_strerror(int r)
{
	switch (r) {
	case KC_OK: return "done";
	case KC_NOSERVICE: return "the keychain service isn't running";
	case KC_LOCKED: return "the keychain is locked";
	case KC_NOTFOUND: return "there's no such password in the keychain";
	case KC_WRONG: return "that password is wrong";
	case KC_MISMATCH: return "the keychain's password needs updating to your login password";
	case KC_NONE: return "there's no keychain yet";
	default: return "the keychain couldn't do that";
	}
}
