/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Small helpers: where Mail keeps things, dates for people and for headers, random
 * numbers, and IMAP's modified UTF-7 mailbox names. */
#include "mail.h"
#include <glib/gstdio.h>
#include <openssl/rand.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

gboolean mail_debug;

void dbg(const char *fmt, ...)
{
	if (!mail_debug)
		return;
	va_list ap;
	va_start(ap, fmt);
	char *s = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	g_printerr("g4-mail: %s\n", s);
	g_free(s);
}

/* A folder of our own, made if need be, that only its owner can open. */
static const char *own_dir(char **cache, const char *base, const char *leaf)
{
	if (!*cache) {
		*cache = g_build_filename(base, leaf, NULL);
		g_mkdir_with_parents(*cache, 0700);
		g_chmod(*cache, 0700);
	}
	return *cache;
}

const char *dir_config(void)
{
	static char *d;
	return own_dir(&d, g_get_user_config_dir(), "g4linux/mail");
}

const char *dir_data(void)
{
	static char *d;
	return own_dir(&d, g_get_user_data_dir(), "g4linux/mail");
}

const char *dir_runtime(void)
{
	static char *d;
	const char *base = g_get_user_runtime_dir();
	return own_dir(&d, base && *base ? base : g_get_tmp_dir(), "g4-mail");
}

/* ---- Dates ---- */

static char *lower_ampm(char *s)
{
	/* "6:24 PM" -> "6:24 pm", as New Zealand writes it */
	for (char *p = s; *p; p++)
		if ((p[0] == 'A' || p[0] == 'P') && p[1] == 'M' && (p[2] == 0 || p[2] == ' '))
			p[0] = g_ascii_tolower(p[0]), p[1] = 'm';
	return s;
}

static char *time_of(GDateTime *d)
{
	char *s = g_date_time_format(d, "%-l:%M %p");   /* (no figure space before one-digit hours) */
	g_strstrip(s);
	return lower_ampm(s);
}

char *fmt_list_date(gint64 t)
{
	if (t <= 0)
		return g_strdup("");
	GDateTime *d = g_date_time_new_from_unix_local(t);
	GDateTime *now = g_date_time_new_now_local();
	if (!d || !now) {
		if (d)
			g_date_time_unref(d);
		if (now)
			g_date_time_unref(now);
		return g_strdup("");
	}
	int dy = g_date_time_get_year(d), dd = g_date_time_get_day_of_year(d);
	int ny = g_date_time_get_year(now), nd = g_date_time_get_day_of_year(now);
	GDateTime *today = g_date_time_new_local(ny, g_date_time_get_month(now), g_date_time_get_day_of_month(now), 0, 0, 0);
	gint64 since = g_date_time_difference(today, d);   /* microseconds before today began */
	char *s;
	if (dy == ny && dd == nd)
		s = time_of(d);
	else if (since > 0 && since <= G_TIME_SPAN_DAY)
		s = g_strdup("Yesterday");
	else if (since > 0 && since < 6 * G_TIME_SPAN_DAY)
		s = g_date_time_format(d, "%A");
	else
		s = g_date_time_format(d, "%x");
	g_date_time_unref(today);
	g_date_time_unref(d);
	g_date_time_unref(now);
	return s;
}

char *fmt_long_date(gint64 t)
{
	if (t <= 0)
		return g_strdup("");
	GDateTime *d = g_date_time_new_from_unix_local(t);
	if (!d)
		return g_strdup("");
	char *day = g_date_time_format(d, "%e %B %Y");
	char *tm = time_of(d);
	char *s = g_strdup_printf("%s at %s", g_strstrip(day), tm);
	g_free(day);
	g_free(tm);
	g_date_time_unref(d);
	return s;
}

char *fmt_size(gint64 n)
{
	if (n < 1000)
		return g_strdup_printf("%d bytes", (int)n);
	if (n < 1000 * 1000)
		return g_strdup_printf("%d KB", (int)((n + 999) / 1000));
	return g_strdup_printf("%.1f MB", n / 1e6);
}

static const char *const WDAY[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
static const char *const MON[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

char *rfc5322_date(gint64 t)
{
	GDateTime *d = g_date_time_new_from_unix_local(t);
	gint64 off = g_date_time_get_utc_offset(d) / G_TIME_SPAN_MINUTE;
	char sign = off < 0 ? '-' : '+';
	if (off < 0)
		off = -off;
	char *s = g_strdup_printf("%s, %d %s %d %02d:%02d:%02d %c%02d%02d",
				  WDAY[g_date_time_get_day_of_week(d) - 1], g_date_time_get_day_of_month(d),
				  MON[g_date_time_get_month(d) - 1], g_date_time_get_year(d),
				  g_date_time_get_hour(d), g_date_time_get_minute(d), g_date_time_get_second(d),
				  sign, (int)(off / 60), (int)(off % 60));
	g_date_time_unref(d);
	return s;
}

/* "Tue, 15 Dec 2026 13:45:00 +1300", and the many ways it's written wrong: no day
 * name, two-digit years, no seconds, zone names, comments. */
gint64 parse_rfc5322_date(const char *s)
{
	if (!s)
		return 0;
	int day = 0, year = 0, mon = -1, h = 0, m = 0, sec = 0, zone = 0;
	char buf[256];
	g_strlcpy(buf, s, sizeof buf);
	char *save = NULL;
	for (char *tok = strtok_r(buf, " ,\t\r\n", &save); tok; tok = strtok_r(NULL, " ,\t\r\n", &save)) {
		if (*tok == '(')
			break;
		if (g_ascii_isdigit(*tok) && strchr(tok, ':')) {
			sscanf(tok, "%d:%d:%d", &h, &m, &sec);
		} else if ((*tok == '+' || *tok == '-') && strlen(tok) == 5 && g_ascii_isdigit(tok[1])) {
			int v = atoi(tok + 1);
			zone = (v / 100) * 60 + v % 100;
			if (*tok == '-')
				zone = -zone;
		} else if (g_ascii_isdigit(*tok)) {
			int v = atoi(tok);
			if (!day && strlen(tok) <= 2 && v >= 1 && v <= 31)
				day = v;
			else if (!year)
				year = v < 50 ? 2000 + v : v < 1000 ? 1900 + v : v;
		} else if (g_ascii_isalpha(*tok)) {
			for (int i = 0; i < 12; i++)
				if (!g_ascii_strncasecmp(tok, MON[i], 3))
					mon = i;
			if (!g_ascii_strcasecmp(tok, "EDT")) zone = -4 * 60;
			else if (!g_ascii_strcasecmp(tok, "EST") || !g_ascii_strcasecmp(tok, "CDT")) zone = -5 * 60;
			else if (!g_ascii_strcasecmp(tok, "CST") || !g_ascii_strcasecmp(tok, "MDT")) zone = -6 * 60;
			else if (!g_ascii_strcasecmp(tok, "MST") || !g_ascii_strcasecmp(tok, "PDT")) zone = -7 * 60;
			else if (!g_ascii_strcasecmp(tok, "PST")) zone = -8 * 60;
		}
	}
	if (mon < 0 || !day || !year || day > 31 || h > 23 || m > 59 || sec > 60)
		return 0;
	GTimeZone *tz = g_time_zone_new_offset(zone * 60);
	GDateTime *d = g_date_time_new(tz, year, mon + 1, day, h, m, sec > 59 ? 59 : sec);
	g_time_zone_unref(tz);
	if (!d)
		return 0;
	gint64 t = g_date_time_to_unix(d);
	g_date_time_unref(d);
	return t;
}

void random_hex(char *out, int nbytes)
{
	unsigned char b[64];
	if (nbytes > 64)
		nbytes = 64;
	if (RAND_bytes(b, nbytes) != 1)
		for (int i = 0; i < nbytes; i++)
			b[i] = (unsigned char)g_random_int();
	for (int i = 0; i < nbytes; i++)
		sprintf(out + 2 * i, "%02x", b[i]);
	out[2 * nbytes] = 0;
}

/* ---- Strings ---- */

char *str_squash(const char *s)
{
	GString *o = g_string_new(NULL);
	gboolean space = FALSE;
	for (const char *p = s ? s : ""; *p; p++) {
		if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == '\f' || *p == '\v') {
			space = o->len > 0;
			continue;
		}
		if (space)
			g_string_append_c(o, ' ');
		space = FALSE;
		g_string_append_c(o, *p);
	}
	return g_string_free(o, FALSE);
}

char *str_ellipsize(const char *s, int max)
{
	if (!s)
		return g_strdup("");
	if (g_utf8_strlen(s, -1) <= max)
		return g_strdup(s);
	const char *end = g_utf8_offset_to_pointer(s, max);
	char *head = g_strndup(s, end - s);
	char *r = g_strconcat(g_strchomp(head), "…", NULL);
	g_free(head);
	return r;
}

gboolean str_has_8bit(const char *s, gssize n)
{
	if (n < 0)
		n = strlen(s);
	for (gssize i = 0; i < n; i++)
		if ((unsigned char)s[i] >= 0x80)
			return TRUE;
	return FALSE;
}

int str_ncase_has_prefix(const char *s, const char *prefix)
{
	return s && !g_ascii_strncasecmp(s, prefix, strlen(prefix));
}

guint64 hash64(const char *s)
{
	guint64 h = 0xcbf29ce484222325ULL;
	for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
		h ^= g_ascii_tolower(*p);
		h *= 0x100000001b3ULL;
	}
	return h & 0x7fffffffffffffffULL;   /* fits SQLite's signed integers */
}

void wipe_free(char *s)
{
	if (!s)
		return;
	volatile char *p = s;
	while (*p)
		*p++ = 0;
	g_free(s);
}

char *imap_quote(const char *s)
{
	GString *o = g_string_new("\"");
	for (const char *p = s; *p; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_c(o, '\\');
		g_string_append_c(o, *p);
	}
	g_string_append_c(o, '"');
	return g_string_free(o, FALSE);
}

/* ---- Modified UTF-7 (RFC 3501 5.1.3): "&" starts base64 of UTF-16 (big-endian, as
 * the RFC says, whatever the processor), "," for "/", "&-" for "&". ---- */

static const char MB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+,";

char *mutf7_decode(const char *s)
{
	GString *o = g_string_new(NULL);
	for (const char *p = s; *p;) {
		if (*p != '&') {
			g_string_append_c(o, *p++);
			continue;
		}
		p++;
		if (*p == '-') {
			g_string_append_c(o, '&');
			p++;
			continue;
		}
		guint32 bits = 0;
		int nbits = 0;
		guint16 hi = 0;
		while (*p && *p != '-') {
			const char *k = strchr(MB64, *p);
			if (!k) {
				break;
			}
			bits = (bits << 6) | (guint32)(k - MB64);
			nbits += 6;
			p++;
			if (nbits >= 16) {
				nbits -= 16;
				guint16 u = (bits >> nbits) & 0xffff;
				if (u >= 0xd800 && u < 0xdc00) {
					hi = u;
				} else {
					gunichar c = u;
					if (u >= 0xdc00 && u < 0xe000 && hi)
						c = 0x10000 + ((hi - 0xd800) << 10) + (u - 0xdc00);
					hi = 0;
					g_string_append_unichar(o, c);
				}
			}
		}
		if (*p == '-')
			p++;
	}
	if (!g_utf8_validate(o->str, o->len, NULL)) {
		g_string_free(o, TRUE);
		return g_strdup(s);
	}
	return g_string_free(o, FALSE);
}

char *mutf7_encode(const char *s)
{
	GString *o = g_string_new(NULL);
	for (const char *p = s; *p;) {
		gunichar c = g_utf8_get_char(p);
		if (c >= 0x20 && c < 0x7f) {
			if (c == '&')
				g_string_append(o, "&-");
			else
				g_string_append_c(o, (char)c);
			p = g_utf8_next_char(p);
			continue;
		}
		g_string_append_c(o, '&');
		guint32 bits = 0;
		int nbits = 0;
		while (*p) {
			c = g_utf8_get_char(p);
			if (c >= 0x20 && c < 0x7f)
				break;
			guint16 units[2];
			int nu = 1;
			if (c >= 0x10000) {
				units[0] = 0xd800 + ((c - 0x10000) >> 10);
				units[1] = 0xdc00 + ((c - 0x10000) & 0x3ff);
				nu = 2;
			} else {
				units[0] = (guint16)c;
			}
			for (int i = 0; i < nu; i++) {
				bits = (bits << 16) | units[i];
				nbits += 16;
				while (nbits >= 6) {
					nbits -= 6;
					g_string_append_c(o, MB64[(bits >> nbits) & 63]);
				}
			}
			p = g_utf8_next_char(p);
		}
		if (nbits)
			g_string_append_c(o, MB64[(bits << (6 - nbits)) & 63]);
		g_string_append_c(o, '-');
	}
	return g_string_free(o, FALSE);
}
