/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sending, by SMTP submission (RFC 6409): TLS from the start on 465, or STARTTLS on
 * 587 (and then only if the server agrees: never in the clear), AUTH PLAIN or LOGIN
 * (or, signed in with Google or Microsoft, an access token by XOAUTH2, or OAUTHBEARER
 * where only that is offered), one MAIL FROM, a RCPT TO for each person (Bcc included, though it isn't in the
 * message), and the message with its lines dot-stuffed. The greeting names no
 * computer: Mail says EHLO [127.0.0.1], as privacy-minded mail programs do. */
#include "mail.h"
#include <stdarg.h>

typedef struct {
	Conn *c;
	GString *line;
	GPtrArray *ext;      /* EHLO's extensions, upper case */
	char *host;
	int code;
	GString *text;       /* the reply's text, all lines */
} Smtp;

static gboolean reply(Smtp *s, GError **err)
{
	g_string_truncate(s->text, 0);
	for (int n = 0; n < 200; n++) {
		if (!conn_read_line(s->c, s->line, 120000, err))
			return FALSE;
		const char *l = s->line->str;
		if (s->line->len < 3 || !g_ascii_isdigit(l[0]) || !g_ascii_isdigit(l[1]) || !g_ascii_isdigit(l[2])) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s answered in a way Mail can’t read.", s->host);
			return FALSE;
		}
		s->code = atoi(l);
		dbg("S: %.60s", l);
		if (s->text->len)
			g_string_append_c(s->text, ' ');
		g_string_append(s->text, s->line->len > 4 ? l + 4 : "");
		if (s->line->len == 3 || l[3] == ' ')
			return TRUE;
	}
	g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s’s answer went on too long.", s->host);
	return FALSE;
}

/* Send a command (secret: don't log it) and read the reply; want: the first digit expected. */
static gboolean say(Smtp *s, int want, gboolean secret, GError **err, const char *fmt, ...) G_GNUC_PRINTF(5, 6);
static gboolean say(Smtp *s, int want, gboolean secret, GError **err, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	char *c = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	if (secret)
		dbg("C: %.*s ***", (int)strcspn(c, " "), c);
	else
		dbg("C: %.60s", c);
	gboolean ok = conn_printf(s->c, err, "%s\r\n", c);
	memset(c, 0, strlen(c));
	g_free(c);
	if (!ok || !reply(s, err))
		return FALSE;
	if (s->code / 100 != want) {
		int code = s->code == 535 || s->code == 534 || s->code == 530 ? MAIL_ERR_AUTH : MAIL_ERR_PROTO;
		g_set_error(err, MAIL_ERROR, code, "%s", s->text->str);
		return FALSE;
	}
	return TRUE;
}

static gboolean has(Smtp *s, const char *ext)
{
	gsize n = strlen(ext);
	for (guint i = 0; i < s->ext->len; i++) {
		const char *e = s->ext->pdata[i];
		if (!g_ascii_strncasecmp(e, ext, n) && (e[n] == 0 || e[n] == ' ' || e[n] == '='))
			return TRUE;
	}
	return FALSE;
}

static const char *ext_arg(Smtp *s, const char *ext)
{
	gsize n = strlen(ext);
	for (guint i = 0; i < s->ext->len; i++) {
		const char *e = s->ext->pdata[i];
		if (!g_ascii_strncasecmp(e, ext, n) && (e[n] == ' ' || e[n] == '='))
			return e + n + 1;
	}
	return NULL;
}

/* EHLO, keeping each extension line. */
static gboolean ehlo_ext(Smtp *s, GError **err)
{
	dbg("C: EHLO [127.0.0.1]");
	if (!conn_printf(s->c, err, "EHLO [127.0.0.1]\r\n"))
		return FALSE;
	g_ptr_array_set_size(s->ext, 0);
	for (int n = 0; n < 200; n++) {
		if (!conn_read_line(s->c, s->line, 60000, err))
			return FALSE;
		const char *l = s->line->str;
		if (s->line->len < 3 || !g_ascii_isdigit(l[0])) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s answered in a way Mail can’t read.", s->host);
			return FALSE;
		}
		s->code = atoi(l);
		if (s->code / 100 != 2) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s", s->line->len > 4 ? l + 4 : l);
			return FALSE;
		}
		if (n > 0 && s->line->len > 4)
			g_ptr_array_add(s->ext, g_ascii_strup(l + 4, -1));
		if (s->line->len == 3 || l[3] == ' ')
			return TRUE;
	}
	return FALSE;
}

static void smtp_free(Smtp *s)
{
	if (s->c) {
		if (!conn_woken(s->c))
			conn_printf(s->c, NULL, "QUIT\r\n");
		conn_close(s->c);
	}
	g_string_free(s->line, TRUE);
	g_string_free(s->text, TRUE);
	g_ptr_array_free(s->ext, TRUE);
	g_free(s->host);
}

/* An access token: one line with the initial response; a refusal comes as a 334
 * challenge (JSON, why), answered with an empty line (XOAUTH2) or ^A (OAUTHBEARER),
 * then the 535. */
static gboolean auth_bearer(Smtp *s, const char *mechs, const char *user, const char *token, int port, GError **err)
{
	gboolean xo = strstr(mechs, " XOAUTH2 ") != NULL, ob = strstr(mechs, " OAUTHBEARER ") != NULL;
	if (!xo && !ob) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_AUTH, "%s doesn’t take a sign-in token (no XOAUTH2 or OAUTHBEARER).", s->host);
		return FALSE;
	}
	char *raw = xo ? g_strdup_printf("user=%s\001auth=Bearer %s\001\001", user, token)
		       : g_strdup_printf("n,a=%s,\001host=%s\001port=%d\001auth=Bearer %s\001\001", user, s->host, port, token);
	char *b = g_base64_encode((guchar *)raw, strlen(raw));
	wipe_free(raw);
	dbg("C: AUTH %s ***", xo ? "XOAUTH2" : "OAUTHBEARER");
	gboolean ok = conn_printf(s->c, err, "AUTH %s %s\r\n", xo ? "XOAUTH2" : "OAUTHBEARER", b) && reply(s, err);
	wipe_free(b);
	if (ok && s->code == 334) {
		dbg("%s: the sign-in token was refused", s->host);
		ok = conn_printf(s->c, err, "%s\r\n", xo ? "" : "AQ==") && reply(s, err);
	}
	if (ok && s->code / 100 != 2) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_AUTH, "%s", s->text->str);
		ok = FALSE;
	}
	return ok;
}

static gboolean smtp_open(Smtp *s, const char *host, int port, gboolean tls, const char *user, const char *pass,
			  gboolean bearer, GError **err)
{
	s->line = g_string_new(NULL);
	s->text = g_string_new(NULL);
	s->ext = g_ptr_array_new_with_free_func(g_free);
	s->host = g_strdup(host);
	s->c = conn_open(host, port, tls, 60, err);
	if (!s->c || !reply(s, err))
		return FALSE;
	if (s->code != 220) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "%s isn’t taking mail: %s", host, s->text->str);
		return FALSE;
	}
	if (!ehlo_ext(s, err))
		return FALSE;
	if (!tls) {
		if (!has(s, "STARTTLS")) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_TLS,
				    "%s doesn’t offer a secure connection on port %d (no STARTTLS). Mail only sends securely.", host, port);
			return FALSE;
		}
		if (!say(s, 2, FALSE, err, "STARTTLS") || !conn_starttls(s->c, err))
			return FALSE;
		/* forget everything said before TLS, and ask again */
		if (!ehlo_ext(s, err))
			return FALSE;
	}
	if (!user || !*user)
		return TRUE;    /* a server that takes mail without logging in (on its own network) */
	if (!pass) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_NO_PASSWORD, "No password.");
		return FALSE;
	}
	const char *auth = ext_arg(s, "AUTH");
	char *mechs = auth ? g_strdup_printf(" %s ", auth) : g_strdup("");
	gboolean ok;
	if (bearer) {
		ok = auth_bearer(s, mechs, user, pass, port, err);
	} else if (strstr(mechs, " PLAIN ")) {
		gsize ul = strlen(user), pl = strlen(pass);
		char *raw = g_malloc(ul + pl + 2);
		raw[0] = 0;
		memcpy(raw + 1, user, ul);
		raw[ul + 1] = 0;
		memcpy(raw + ul + 2, pass, pl);
		char *b = g_base64_encode((guchar *)raw, ul + pl + 2);
		memset(raw, 0, ul + pl + 2);
		g_free(raw);
		ok = say(s, 2, TRUE, err, "AUTH PLAIN %s", b);
		wipe_free(b);
	} else if (strstr(mechs, " LOGIN ")) {
		char *bu = g_base64_encode((const guchar *)user, strlen(user));
		char *bp = g_base64_encode((const guchar *)pass, strlen(pass));
		ok = say(s, 3, FALSE, err, "AUTH LOGIN") && say(s, 3, TRUE, err, "%s", bu) && say(s, 2, TRUE, err, "%s", bp);
		g_free(bu);
		wipe_free(bp);
	} else {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_AUTH, "%s doesn’t accept a password Mail can send%s%s.", host,
			    auth ? " (it offers: " : "", auth ? auth : "");
		ok = FALSE;
	}
	g_free(mechs);
	if (!ok && err && *err && (*err)->code == MAIL_ERR_PROTO)
		(*err)->code = MAIL_ERR_AUTH;
	return ok;
}

gboolean smtp_check(const char *host, int port, gboolean tls, const char *user, const char *pass, gboolean bearer,
		    GError **err)
{
	Smtp s = {0};
	gboolean ok = smtp_open(&s, host, port, tls, user, pass, bearer, err);
	smtp_free(&s);
	return ok;
}

gboolean smtp_send(const char *host, int port, gboolean tls, const char *user, const char *pass, gboolean bearer,
		   const char *from, GPtrArray *rcpts, GBytes *msg, GError **err)
{
	Smtp s = {0};
	gboolean ok = smtp_open(&s, host, port, tls, user, pass, bearer, err);
	gsize n = 0;
	const char *d = g_bytes_get_data(msg, &n);
	if (ok) {
		gboolean utf8 = str_has_8bit(from, -1);
		for (guint i = 0; i < rcpts->len; i++)
			utf8 |= str_has_8bit(rcpts->pdata[i], -1);
		if (utf8 && !has(&s, "SMTPUTF8")) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO,
				    "%s can’t send to addresses with letters outside English (no SMTPUTF8).", host);
			ok = FALSE;
		}
		if (ok) {
			GString *opt = g_string_new(NULL);
			if (has(&s, "SIZE"))
				g_string_append_printf(opt, " SIZE=%" G_GSIZE_FORMAT, n);
			if (has(&s, "8BITMIME"))
				g_string_append(opt, " BODY=8BITMIME");
			if (utf8)
				g_string_append(opt, " SMTPUTF8");
			const char *max = ext_arg(&s, "SIZE");
			guint64 limit = max ? g_ascii_strtoull(max, NULL, 10) : 0;
			if (limit > 0 && n > limit) {
				char *ls = fmt_size((gint64)limit);
				g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "The message is too big for %s (it takes up to %s).", host, ls);
				g_free(ls);
				ok = FALSE;
			}
			ok = ok && say(&s, 2, FALSE, err, "MAIL FROM:<%s>%s", from, opt->str);
			g_string_free(opt, TRUE);
		}
		for (guint i = 0; ok && i < rcpts->len; i++) {
			ok = say(&s, 2, FALSE, err, "RCPT TO:<%s>", (const char *)rcpts->pdata[i]);
			if (!ok)
				g_prefix_error(err, "%s: ", (const char *)rcpts->pdata[i]);
		}
		ok = ok && say(&s, 3, FALSE, err, "DATA");
	}
	if (ok) {
		/* the message, a dot doubled at the start of a line, then CRLF.CRLF */
		GString *o = g_string_sized_new(n + n / 50 + 8);
		gboolean bol = TRUE;
		for (gsize i = 0; i < n; i++) {
			char c = d[i];
			if (bol && c == '.')
				g_string_append_c(o, '.');
			if (c == '\n' && (i == 0 || d[i - 1] != '\r'))
				g_string_append_c(o, '\r');
			g_string_append_c(o, c);
			bol = c == '\n';
			if (o->len > (1 << 18)) {
				ok = conn_write(s.c, o->str, o->len, err);
				g_string_truncate(o, 0);
				if (!ok)
					break;
			}
		}
		if (ok) {
			if (!bol)
				g_string_append(o, "\r\n");
			g_string_append(o, ".\r\n");
			ok = conn_write(s.c, o->str, o->len, err) && reply(&s, err);
			if (ok && s.code / 100 != 2) {
				g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s", s.text->str);
				ok = FALSE;
			}
		}
		g_string_free(o, TRUE);
	}
	smtp_free(&s);
	return ok;
}
