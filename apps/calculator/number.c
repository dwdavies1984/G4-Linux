/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Decimal numbers (_Decimal128: 34 significant digits, worked in decimal as on paper):
 * reading them from what was typed, rounding them, and showing them.
 *
 * glibc's printf knows nothing of decimal numbers, so they are shown by taking their
 * digits out exactly: the number is scaled by a power of ten (exact in decimal) until
 * it is a whole number of 34 digits, and split into two halves that fit a 64-bit
 * integer. The rest is work on that string of digits. */
#include "calculator.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

Dec dec_nan(void)
{
	return (Dec)__builtin_nan("");
}

Dec dec_inf(void)
{
	return (Dec)__builtin_inf();
}

gboolean dec_is_nan(Dec x)
{
	return x != x;
}

gboolean dec_is_inf(Dec x)
{
	return x == x && x - x != x - x;
}

Dec dec_pow10(int n)
{
	Dec r = 1.DL, b = 10.DL;
	int k = n < 0 ? -n : n;
	while (k) {
		if (k & 1)
			r *= b;
		k >>= 1;
		if (k)
			b *= b;
	}
	return n < 0 ? 1.DL / r : r;
}

/* The power of ten of A's first digit (A > 0): 2 for 345, -1 for 0.3. */
static int exponent_of(Dec a)
{
	int e = 0;
	while (a >= 1e300DL) {
		a /= 1e300DL;
		e += 300;
	}
	while (a < 1e-300DL) {
		a *= 1e300DL;
		e -= 300;
	}
	int g = (int)floor(log10((double)a));
	while (g < 400 && a >= dec_pow10(g + 1))
		g++;
	while (g > -400 && a < dec_pow10(g))
		g--;
	return e + g;
}

/* A's 34 digits (A > 0, its first digit's power of ten E), exactly, into D. */
static void digits_of(Dec a, int e, char d[35])
{
	Dec s = a * dec_pow10(33 - e);
	unsigned long long hi = (unsigned long long)(s / 1e17DL);
	Dec lo = s - (Dec)hi * 1e17DL;
	unsigned long long l = (unsigned long long)lo;
	if (hi > 99999999999999999ULL) {        /* (can't be: rounding to be safe) */
		hi = 99999999999999999ULL;
		l = 99999999999999999ULL;
	}
	snprintf(d, 35, "%017llu%017llu", hi, l);
}

/* Round the 34 digits D (first digit's power of ten *E) to N significant digits, half
 * away from zero. */
static void round_digits(char d[35], int *e, int n)
{
	if (n >= 34)
		return;
	if (n < 1)
		n = 1;
	gboolean up = d[n] >= '5';
	memset(d + n, '0', 34 - n);
	if (!up)
		return;
	int i = n - 1;
	while (i >= 0 && d[i] == '9')
		d[i--] = '0';
	if (i >= 0) {
		d[i]++;
	} else {
		d[0] = '1';
		(*e)++;
	}
}

/* How many of the digits count (the rest are zeros). */
static int significant(const char d[35])
{
	int n = 34;
	while (n > 1 && d[n - 1] == '0')
		n--;
	return n;
}

static Dec from_digits(gboolean neg, const char d[35], int e)
{
	char s[64];
	snprintf(s, sizeof s, "%s0.%se%d", neg ? "-" : "", d, e + 1);
	Dec v = 0;
	dec_parse(s, &v);
	return v;
}

gboolean dec_is_integer(Dec x)
{
	if (x == 0)
		return TRUE;
	if (dec_is_nan(x) || dec_is_inf(x))
		return FALSE;
	Dec a = x < 0 ? -x : x;
	if (a >= 1e34DL)
		return TRUE;
	if (a < 1)
		return FALSE;
	int e = exponent_of(a);
	char d[35];
	digits_of(a, e, d);
	return significant(d) <= e + 1;
}

Dec dec_trunc(Dec x)
{
	if (dec_is_nan(x) || dec_is_inf(x))
		return x;
	Dec a = x < 0 ? -x : x;
	if (a >= 1e34DL)
		return x;
	if (a < 1)
		return 0;
	if (a < 1e18DL)
		return (Dec)(long long)x;
	int e = exponent_of(a);
	char d[35];
	digits_of(a, e, d);
	memset(d + e + 1, '0', 33 - e);
	return from_digits(x < 0, d, e);
}

Dec dec_round_sig(Dec x, int sig)
{
	if (x == 0 || dec_is_nan(x) || dec_is_inf(x))
		return x;
	Dec a = x < 0 ? -x : x;
	int e = exponent_of(a);
	char d[35];
	digits_of(a, e, d);
	round_digits(d, &e, sig);
	return from_digits(x < 0, d, e);
}

Dec dec_from_ld(long double x)
{
	if (isnan(x))
		return dec_nan();
	if (isinf(x))
		return x < 0 ? -dec_inf() : dec_inf();
	char s[64];
	snprintf(s, sizeof s, "%.17Le", x);
	Dec v = 0;
	return dec_parse(s, &v) ? v : dec_nan();
}

/* "-12.5e-3", and the like. Digits past 34 are dropped. */
gboolean dec_parse(const char *s, Dec *out)
{
	Dec m = 0;
	int frac = 0, ndig = 0;
	gboolean neg = FALSE, dot = FALSE, any = FALSE;
	while (*s == ' ')
		s++;
	if (*s == '+' || *s == '-')
		neg = *s++ == '-';
	for (; *s; s++) {
		if (g_ascii_isdigit(*s)) {
			any = TRUE;
			if (ndig < 34) {
				m = m * 10 + (*s - '0');
				if (m != 0)
					ndig++;
				if (dot)
					frac++;
			} else if (!dot) {
				frac--;
			}
		} else if (*s == '.' && !dot) {
			dot = TRUE;
		} else {
			break;
		}
	}
	if (!any)
		return FALSE;
	long ex = 0;
	if (*s == 'e' || *s == 'E') {
		s++;
		gboolean eneg = FALSE;
		if (*s == '+' || *s == '-')
			eneg = *s++ == '-';
		while (g_ascii_isdigit(*s)) {
			if (ex < 100000)
				ex = ex * 10 + (*s - '0');
			s++;
		}
		if (eneg)
			ex = -ex;
	}
	while (*s == ' ')
		s++;
	if (*s)
		return FALSE;
	long p = ex - frac;
	Dec v;
	if (m == 0)
		v = 0;
	else if (p > 7000)
		v = dec_inf();
	else if (p < -7000)
		v = 0;
	else
		v = m * dec_pow10((int)p);
	*out = neg ? -v : v;
	return TRUE;
}

static void put_whole(GString *s, const char *d, int n, gboolean seps)
{
	for (int i = 0; i < n; i++) {
		if (seps && i > 0 && (n - i) % 3 == 0)
			g_string_append_c(s, ',');
		g_string_append_c(s, d[i]);
	}
}

static char *format(Dec x, gboolean seps, int maxsig)
{
	if (dec_is_nan(x))
		return g_strdup("Not a number");
	if (dec_is_inf(x))
		return g_strdup("Error");
	if (x == 0)
		return g_strdup("0");
	gboolean neg = x < 0;
	Dec a = neg ? -x : x;
	int e = exponent_of(a);
	char d[35];
	digits_of(a, e, d);
	GString *s = g_string_new(neg ? "-" : "");
	/* Whole numbers of up to 20 digits, every digit (2^64 is 18,446,744,073,709,551,616). */
	if (e >= 0 && e < 20 && significant(d) <= e + 1) {
		put_whole(s, d, e + 1, seps);
		return g_string_free(s, FALSE);
	}
	/* Otherwise 16 significant digits, fewer after a few noughts (0.000123...). */
	round_digits(d, &e, e < 0 ? maxsig + 1 + e : maxsig);
	int n = significant(d);
	if (e >= 0 && e < maxsig) {
		put_whole(s, d, e + 1, seps);
		if (n > e + 1) {
			g_string_append_c(s, '.');
			g_string_append_len(s, d + e + 1, n - e - 1);
		}
	} else if (e < 0 && e >= -8) {
		g_string_append(s, "0.");
		for (int i = -1; i > e; i--)
			g_string_append_c(s, '0');
		g_string_append_len(s, d, n);
	} else {
		digits_of(a, exponent_of(a), d);
		e = exponent_of(a);
		round_digits(d, &e, maxsig);
		n = significant(d);
		g_string_append_c(s, d[0]);
		if (n > 1) {
			g_string_append_c(s, '.');
			g_string_append_len(s, d + 1, n - 1);
		}
		g_string_append_printf(s, "e%d", e);
	}
	return g_string_free(s, FALSE);
}

char *dec_format(Dec x, gboolean seps)
{
	return format(x, seps, 16);
}

/* With exactly PLACES digits after the point (View > Decimal Places), rounded half away
 * from zero: 2 as 2.00, 1/3 as 0.33. Numbers too big for that (20 digits and more) are
 * shown as usual. */
char *dec_format_places(Dec x, gboolean seps, int places)
{
	if (places < 0 || dec_is_nan(x) || dec_is_inf(x))
		return format(x, seps, 16);
	Dec a = x < 0 ? -x : x;
	if (a >= 1e20DL)
		return format(x, seps, 16);
	char d[35];
	int e = -1000;
	gboolean zero = TRUE;
	if (a != 0) {
		e = exponent_of(a);
		digits_of(a, e, d);
		int n = e + 1 + places;         /* the digits down to the last place */
		if (n >= 1) {
			round_digits(d, &e, n);
			zero = FALSE;
		} else if (n == 0 && d[0] >= '5') {
			memset(d, '0', 34);         /* 0.006 to two places is 0.01 */
			d[0] = '1';
			e++;
			zero = FALSE;
		}
	}
	GString *s = g_string_new(x < 0 && !zero ? "-" : "");
	if (zero || e < 0) {
		g_string_append_c(s, '0');
	} else {
		char whole[24];
		for (int i = 0; i <= e; i++)
			whole[i] = i < 34 ? d[i] : '0';
		put_whole(s, whole, e + 1, seps);
	}
	if (places > 0) {
		g_string_append_c(s, '.');
		for (int p = 1; p <= places; p++) {
			int i = e + p;              /* the digit for 10^-p */
			g_string_append_c(s, zero || i < 0 || i >= 34 ? '0' : d[i]);
		}
	}
	return g_string_free(s, FALSE);
}

char *dec_plain(Dec x)
{
	return format(x, FALSE, 16);
}

/* X to the whole power N, by squaring: exact while the digits last. */
Dec dec_powi(Dec x, long n)
{
	gboolean inv = n < 0;
	unsigned long k = inv ? -(unsigned long)n : (unsigned long)n;
	Dec r = 1, b = x;
	while (k) {
		if (k & 1)
			r *= b;
		k >>= 1;
		if (k)
			b *= b;
	}
	return inv ? 1 / r : r;
}
