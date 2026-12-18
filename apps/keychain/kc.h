/* SPDX-License-Identifier: GPL-2.0-or-later */
/* kc.h: the login keychain's insides, shared by g4-keychaind's parts (crypto.c, store.c,
 * keychaind.c). docs/park/keychain.md says how it works. */
#ifndef KC_H
#define KC_H

#include <sqlite3.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define KC_KEY 32             /* AES-256 */
#define KC_NONCE 12           /* GCM's 96-bit nonce, random each time */
#define KC_TAG 16
#define KC_SALT 16
#define KC_SEALED(n) (KC_NONCE + (n) + KC_TAG)
#define KC_PW_MAX 256         /* the longest password taken */
#define KC_SECRET_MAX 8192    /* the longest secret kept */

/* scrypt's cost: N tuned to about half a second on the Mac it's made on, kept in 2^13..2^15 */
#define KC_SCRYPT_R 8
#define KC_SCRYPT_P 1
#define KC_N_MIN (1u << 13)
#define KC_N_MAX (1u << 15)

/* crypto.c (OpenSSL only) */
int kc_random(unsigned char *buf, size_t n);
int kc_scrypt(const char *pw, size_t pwlen, const unsigned char *salt, size_t saltlen,
	      uint64_t n, uint32_t r, uint32_t p, unsigned char key[KC_KEY]);
uint64_t kc_scrypt_tune(double seconds);
/* out gets nonce, ciphertext, tag: KC_SEALED(n) bytes. Returns that length, or -1. */
ssize_t kc_seal(const unsigned char key[KC_KEY], const void *aad, size_t aadlen,
		const void *in, size_t n, unsigned char *out);
/* out gets the plaintext (inlen - KC_NONCE - KC_TAG bytes). -1 if the tag doesn't
 * match: a wrong key, or anything changed. */
ssize_t kc_open(const unsigned char key[KC_KEY], const void *aad, size_t aadlen,
		const unsigned char *in, size_t inlen, unsigned char *out);
void kc_wipe(void *p, size_t n);

/* store.c (SQLite) */
typedef struct {
	sqlite3_int64 id;
	char *kind, *service, *account, *label;
	sqlite3_int64 created, modified;
} KcRow;

sqlite3 *kc_store_open(const char *path);
int kc_meta_get(sqlite3 *db, const char *k, void *buf, size_t size, size_t *len);
int kc_meta_set(sqlite3 *db, const char *k, const void *v, size_t len);
int kc_meta_int(sqlite3 *db, const char *k, sqlite3_int64 *v);
int kc_meta_set_int(sqlite3 *db, const char *k, sqlite3_int64 v);
/* The sealed secret of a row, by its names or its id: 0, or -1 if there's none. */
int kc_item_secret(sqlite3 *db, const char *kind, const char *service, const char *account,
		   unsigned char *buf, size_t size, size_t *len);
int kc_item_by_id(sqlite3 *db, sqlite3_int64 id, KcRow *row, unsigned char *buf, size_t size, size_t *len);
sqlite3_int64 kc_item_put(sqlite3 *db, const char *kind, const char *service, const char *account,
			  const char *label, const unsigned char *sealed, size_t len);
int kc_item_delete(sqlite3 *db, const char *kind, const char *service, const char *account);
int kc_item_delete_id(sqlite3 *db, sqlite3_int64 id);
/* Every row's names (no secrets), or only one kind's: calls f for each. */
int kc_item_list(sqlite3 *db, const char *kind, void (*f)(const KcRow *row, void *data), void *data);
void kc_row_free(KcRow *row);

/* The AAD that ties a secret to its row's names. Returns its length. */
size_t kc_item_aad(const char *kind, const char *service, const char *account, char *out, size_t size);

#endif
