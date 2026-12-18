/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-keychain: the login keychain from a terminal or a script. Passwords and secrets
 * come on standard input (a line each) and go to standard output, never the command line.
 *   g4-keychain status                      none, locked, unlocked or mismatch
 *   g4-keychain unlock                      the password on standard input
 *   g4-keychain lock
 *   g4-keychain list [KIND]                 id, kind, service, account, label (tabs)
 *   g4-keychain get KIND SERVICE [ACCOUNT]  the secret on standard output
 *   g4-keychain set KIND SERVICE ACCOUNT LABEL   the secret on standard input
 *   g4-keychain delete KIND SERVICE [ACCOUNT]
 *   g4-keychain passwd                      the old password, then the new, a line each
 *   g4-keychain update | reset              when the keychain's password isn't the login's */
#define _GNU_SOURCE
#include "kc-client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *line(void)
{
	static char buf[8194];
	if (!fgets(buf, sizeof buf, stdin))
		return NULL;
	buf[strcspn(buf, "\n")] = 0;
	return buf;
}

static int fail(int r)
{
	fprintf(stderr, "g4-keychain: %s\n", kc_strerror(r));
	return r == KC_NOTFOUND ? 3 : r == KC_WRONG ? 4 : r == KC_LOCKED ? 5 : 1;
}

int main(int argc, char **argv)
{
	const char *v = argc > 1 ? argv[1] : "";
	int r;
	if (!strcmp(v, "status") && argc == 2) {
		static const char *w[] = {"none", "locked", "unlocked", "mismatch"};
		int s = kc_state();
		if (s < 0)
			return fail(s);
		puts(w[s]);
		return 0;
	}
	if (!strcmp(v, "unlock") && argc == 2) {
		char *pw = line();
		r = pw ? kc_unlock(pw) : KC_FAIL;
		if (pw)
			explicit_bzero(pw, strlen(pw));
		return r ? fail(r) : 0;
	}
	if (!strcmp(v, "lock") && argc == 2)
		return (r = kc_lock()) ? fail(r) : 0;
	if (!strcmp(v, "list") && argc <= 3) {
		KcItem *it = NULL;
		size_t n = 0;
		if ((r = kc_list(argc == 3 ? argv[2] : NULL, &it, &n)))
			return fail(r);
		for (size_t i = 0; i < n; i++)
			printf("%lld\t%s\t%s\t%s\t%s\n", it[i].id, it[i].kind, it[i].service, it[i].account, it[i].label);
		kc_items_free(it, n);
		return 0;
	}
	if (!strcmp(v, "get") && (argc == 4 || argc == 5)) {
		char *s = kc_get(argv[2], argv[3], argc == 5 ? argv[4] : "", &r);
		if (!s)
			return fail(r);
		puts(s);
		kc_free_secret(s);
		return 0;
	}
	if (!strcmp(v, "set") && argc == 6) {
		char *s = line();
		r = s ? kc_set(argv[2], argv[3], argv[4], argv[5], s) : KC_FAIL;
		if (s)
			explicit_bzero(s, strlen(s));
		return r ? fail(r) : 0;
	}
	if (!strcmp(v, "delete") && (argc == 4 || argc == 5))
		return (r = kc_delete(argv[2], argv[3], argc == 5 ? argv[4] : "")) ? fail(r) : 0;
	if (!strcmp(v, "passwd") && argc == 2) {
		char *o = line(), *old = o ? strdup(o) : NULL, *n = line();
		r = old && n ? kc_passwd(old, n) : KC_FAIL;
		kc_free_secret(old);
		if (n)
			explicit_bzero(n, strlen(n));
		return r ? fail(r) : 0;
	}
	if (!strcmp(v, "update") && argc == 2) {
		char *o = line();
		r = o ? kc_update(o) : KC_FAIL;
		if (o)
			explicit_bzero(o, strlen(o));
		return r ? fail(r) : 0;
	}
	if (!strcmp(v, "reset") && argc == 2)
		return (r = kc_reset()) ? fail(r) : 0;
	fprintf(stderr, "usage: g4-keychain status | unlock | lock | list [KIND] | get KIND SERVICE [ACCOUNT] |\n"
			"       set KIND SERVICE ACCOUNT LABEL | delete KIND SERVICE [ACCOUNT] | passwd | update | reset\n"
			"(passwords and secrets on standard input)\n");
	return 2;
}
