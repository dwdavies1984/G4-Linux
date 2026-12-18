/* SPDX-License-Identifier: GPL-2.0-or-later */
/* crypto.c: the keychain's cryptography, from OpenSSL alone: scrypt for the key from the
 * password, AES-256-GCM (a fresh random 96-bit nonce for every seal) for the master key
 * and each secret, RAND_bytes for the randomness. */
#include "kc.h"

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>
#include <string.h>
#include <time.h>

void kc_wipe(void *p, size_t n)
{
	if (p && n)
		OPENSSL_cleanse(p, n);
}

int kc_random(unsigned char *buf, size_t n)
{
	return RAND_bytes(buf, (int)n) == 1 ? 0 : -1;
}

int kc_scrypt(const char *pw, size_t pwlen, const unsigned char *salt, size_t saltlen,
	      uint64_t n, uint32_t r, uint32_t p, unsigned char key[KC_KEY])
{
	EVP_KDF *kdf = EVP_KDF_fetch(NULL, "SCRYPT", NULL);
	EVP_KDF_CTX *c = kdf ? EVP_KDF_CTX_new(kdf) : NULL;
	EVP_KDF_free(kdf);
	if (!c)
		return -1;
	/* scrypt's own working memory, 128·r·(N+2) + 128·r·p bytes, with room to spare */
	uint64_t maxmem = 128ull * r * (n + 2) + 128ull * r * p + (1u << 20);
	OSSL_PARAM params[] = {
		OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD, (void *)(pw ? pw : ""), pwlen),
		OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)salt, saltlen),
		OSSL_PARAM_construct_uint64(OSSL_KDF_PARAM_SCRYPT_N, &n),
		OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_SCRYPT_R, &r),
		OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_SCRYPT_P, &p),
		OSSL_PARAM_construct_uint64(OSSL_KDF_PARAM_SCRYPT_MAXMEM, &maxmem),
		OSSL_PARAM_construct_end(),
	};
	int ok = EVP_KDF_derive(c, key, KC_KEY, params) == 1;
	EVP_KDF_CTX_free(c);
	if (!ok)
		kc_wipe(key, KC_KEY);
	return ok ? 0 : -1;
}

static double seconds_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* N for about `seconds` here: N = 2^12 timed, scaled, rounded to a power of two, kept
 * to KC_N_MIN..KC_N_MAX (8 to 32 MiB at r = 8). */
uint64_t kc_scrypt_tune(double seconds)
{
	unsigned char salt[KC_SALT] = {0}, key[KC_KEY];
	uint64_t n = 1u << 12;
	double t0 = seconds_now();
	if (kc_scrypt("tune", 4, salt, sizeof salt, n, KC_SCRYPT_R, KC_SCRYPT_P, key) != 0)
		return KC_N_MIN;
	double took = seconds_now() - t0;
	kc_wipe(key, sizeof key);
	while (n < KC_N_MAX && took * 1.41 < seconds) {   /* (doubling while that stays nearer the aim) */
		n <<= 1;
		took *= 2;
	}
	return n < KC_N_MIN ? KC_N_MIN : n;
}

ssize_t kc_seal(const unsigned char key[KC_KEY], const void *aad, size_t aadlen,
		const void *in, size_t n, unsigned char *out)
{
	unsigned char *nonce = out, *ct = out + KC_NONCE, *tag = out + KC_NONCE + n;
	if (kc_random(nonce, KC_NONCE) != 0)
		return -1;
	EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
	int len = 0, ok = c && EVP_EncryptInit_ex(c, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
			  EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_IVLEN, KC_NONCE, NULL) == 1 &&
			  EVP_EncryptInit_ex(c, NULL, NULL, key, nonce) == 1 &&
			  (aadlen == 0 || EVP_EncryptUpdate(c, NULL, &len, aad, (int)aadlen) == 1) &&
			  (n == 0 || EVP_EncryptUpdate(c, ct, &len, in, (int)n) == 1) &&
			  EVP_EncryptFinal_ex(c, ct + (n ? len : 0), &len) == 1 &&
			  EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, KC_TAG, tag) == 1;
	EVP_CIPHER_CTX_free(c);
	return ok ? (ssize_t)KC_SEALED(n) : -1;
}

ssize_t kc_open(const unsigned char key[KC_KEY], const void *aad, size_t aadlen,
		const unsigned char *in, size_t inlen, unsigned char *out)
{
	if (inlen < KC_NONCE + KC_TAG)
		return -1;
	size_t n = inlen - KC_NONCE - KC_TAG;
	unsigned char tag[KC_TAG];
	memcpy(tag, in + KC_NONCE + n, KC_TAG);
	EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
	int len = 0, ok = c && EVP_DecryptInit_ex(c, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
			  EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_IVLEN, KC_NONCE, NULL) == 1 &&
			  EVP_DecryptInit_ex(c, NULL, NULL, key, in) == 1 &&
			  (aadlen == 0 || EVP_DecryptUpdate(c, NULL, &len, aad, (int)aadlen) == 1) &&
			  (n == 0 || EVP_DecryptUpdate(c, out, &len, in + KC_NONCE, (int)n) == 1) &&
			  EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, KC_TAG, tag) == 1 &&
			  EVP_DecryptFinal_ex(c, out + (n ? len : 0), &len) > 0;
	EVP_CIPHER_CTX_free(c);
	if (!ok) {
		kc_wipe(out, n);
		return -1;
	}
	return (ssize_t)n;
}
