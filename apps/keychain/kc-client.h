/* SPDX-License-Identifier: GPL-2.0-or-later */
/* kc-client.h: asking the session's login keychain (g4-keychaind) for passwords. Plain C,
 * no libraries: Mail, Calendar, Contacts, System Settings and Passwords build it in.
 *
 * Kinds: "web" (service: the site, as https://example.com), "mail" (Mail's account id),
 * "account" (Calendar and Contacts' account id). A secret that comes back is the caller's
 * to clear and free with kc_free_secret. */
#ifndef KC_CLIENT_H
#define KC_CLIENT_H

#include <stddef.h>

enum {
	KC_OK = 0,
	KC_NOSERVICE = -1,      /* no keychain service in this session */
	KC_LOCKED = -2,
	KC_NOTFOUND = -3,
	KC_WRONG = -4,          /* a wrong password */
	KC_MISMATCH = -5,       /* the keychain's password isn't the login password yet */
	KC_NONE = -6,           /* no keychain made yet */
	KC_FAIL = -7,
};

enum { KC_STATE_NONE, KC_STATE_LOCKED, KC_STATE_UNLOCKED, KC_STATE_MISMATCH };

typedef struct {
	long long id, modified;
	char *kind, *service, *account, *label;
} KcItem;

int kc_state(void);                                   /* KC_STATE_..., or KC_NOSERVICE */
int kc_unlock(const char *password);
int kc_lock(void);
char *kc_get(const char *kind, const char *service, const char *account, int *result);
int kc_set(const char *kind, const char *service, const char *account, const char *label, const char *secret);
int kc_delete(const char *kind, const char *service, const char *account);
int kc_list(const char *kind, KcItem **items, size_t *n);    /* kind NULL: all */
void kc_items_free(KcItem *items, size_t n);
char *kc_get_id(long long id, int *result);
int kc_delete_id(long long id);
int kc_passwd(const char *old_password, const char *new_password);
int kc_update(const char *old_password);              /* mismatch: to this login's password */
int kc_reset(void);                                   /* mismatch: a new keychain */
void kc_free_secret(char *secret);
const char *kc_strerror(int result);

#endif
