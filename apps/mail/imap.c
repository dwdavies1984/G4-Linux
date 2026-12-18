/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The IMAP protocol (RFC 9051 and 3501), the part a mail program needs: logging in
 * (STARTTLS first where it isn't TLS from the start; AUTHENTICATE PLAIN or LOGIN,
 * only ever inside TLS; or, signed in with Google or Microsoft, an access token by
 * SASL XOAUTH2, or OAUTHBEARER (RFC 7628) where only that is offered), LIST with special-use folders and their counts, SELECT with
 * CONDSTORE, UID SEARCH (ESEARCH when offered), FETCH of headers, structure, previews
 * and whole messages, STORE, MOVE (or COPY and EXPUNGE), APPEND, and IDLE.
 *
 * Responses are read as they come, literals and all: a value is an atom, a string
 * (quoted, or a literal of any bytes), a list, or NIL. Nothing in a response is
 * trusted to be well formed. */
#include "mail.h"
#include <stdarg.h>
#include <stdio.h>

#define MAX_LITERAL (64 << 20)

struct Imap {
	Conn *c;
	GString *line;
	gsize pos;
	GPtrArray *caps;
	int tag;
	char tagbuf[16];
	char *selected;
	guint32 exists, uidvalidity, uidnext;
	guint64 modseq;
	gboolean readonly, expunged, idle_changed;
	char *code;               /* the last tagged OK's response code: "APPENDUID 5 9" */
	char *host;
	int port;
	gboolean have_line;       /* line holds the next one already (read, then handed back) */
	guint caps_gen;           /* counts the times the server said its capabilities */
};

void node_free(Node *n)
{
	if (!n)
		return;
	if (n->kids)
		g_ptr_array_free(n->kids, TRUE);
	g_free(n->s);
	g_free(n);
}

static Node *kid(Node *n, guint i)
{
	return n && n->t == N_LIST && i < n->kids->len ? n->kids->pdata[i] : NULL;
}

static const char *str(Node *n)
{
	return n && (n->t == N_ATOM || n->t == N_STRING) ? n->s : NULL;
}

static guint64 num(Node *n)
{
	const char *s = str(n);
	return s ? g_ascii_strtoull(s, NULL, 10) : 0;
}

/* ---- Reading values ---- */

static int peek(Imap *im)
{
	return im->pos < im->line->len ? (unsigned char)im->line->str[im->pos] : -1;
}

static void skip_sp(Imap *im)
{
	while (peek(im) == ' ')
		im->pos++;
}

static gboolean next_line(Imap *im, GError **err)
{
	im->pos = 0;
	if (im->have_line) {
		im->have_line = FALSE;
		return TRUE;
	}
	return conn_read_line(im->c, im->line, -1, err);
}

static Node *read_node(Imap *im, int depth, GError **err);

static Node *new_node(NodeType t)
{
	Node *n = g_new0(Node, 1);
	n->t = t;
	if (t == N_LIST)
		n->kids = g_ptr_array_new_with_free_func((GDestroyNotify)node_free);
	return n;
}

static Node *read_literal(Imap *im, GError **err)
{
	/* {N} at the end of the line, then N bytes, then the line goes on */
	im->pos++;
	guint64 n = 0;
	while (g_ascii_isdigit(peek(im)) && n < MAX_LITERAL)
		n = n * 10 + (peek(im) - '0'), im->pos++;
	if (peek(im) == '+')
		im->pos++;
	if (peek(im) != '}' || im->pos + 1 != im->line->len || n >= MAX_LITERAL) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s sent something Mail can’t read.", im->host);
		return NULL;
	}
	GString *b = g_string_sized_new(n + 1);
	if (!conn_read_bytes(im->c, b, n, err)) {
		g_string_free(b, TRUE);
		return NULL;
	}
	Node *s = new_node(N_STRING);
	s->len = b->len;
	s->s = g_string_free(b, FALSE);
	if (!next_line(im, err)) {
		node_free(s);
		return NULL;
	}
	return s;
}

static Node *read_node(Imap *im, int depth, GError **err)
{
	skip_sp(im);
	int c = peek(im);
	if (c < 0) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s sent an incomplete answer.", im->host);
		return NULL;
	}
	if (depth > 60) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s sent an answer nested too deeply.", im->host);
		return NULL;
	}
	if (c == '(') {
		im->pos++;
		Node *l = new_node(N_LIST);
		for (;;) {
			skip_sp(im);
			c = peek(im);
			if (c == ')') {
				im->pos++;
				return l;
			}
			if (c < 0) {
				/* lists don't span lines except after literals; this one ended early */
				return l;
			}
			Node *k = read_node(im, depth + 1, err);
			if (!k) {
				node_free(l);
				return NULL;
			}
			g_ptr_array_add(l->kids, k);
		}
	}
	if (c == '"') {
		im->pos++;
		GString *s = g_string_new(NULL);
		while ((c = peek(im)) >= 0 && c != '"') {
			if (c == '\\' && im->pos + 1 < im->line->len)
				im->pos++;
			g_string_append_c(s, im->line->str[im->pos++]);
		}
		if (c == '"')
			im->pos++;
		Node *n = new_node(N_STRING);
		n->len = s->len;
		n->s = g_string_free(s, FALSE);
		return n;
	}
	if (c == '{')
		return read_literal(im, err);
	if (c == '~' && im->pos + 1 < im->line->len && im->line->str[im->pos + 1] == '{') {
		im->pos++;
		return read_literal(im, err);
	}
	/* an atom; "BODY[HEADER.FIELDS (REFERENCES)]<0>" is one, brackets and all */
	GString *s = g_string_new(NULL);
	int bracket = 0;
	while ((c = peek(im)) >= 0) {
		if (!bracket && (c == ' ' || c == '(' || c == ')'))
			break;
		if (c == '[')
			bracket++;
		else if (c == ']' && bracket)
			bracket--;
		g_string_append_c(s, (char)c);
		im->pos++;
	}
	if (!g_ascii_strcasecmp(s->str, "NIL")) {
		g_string_free(s, TRUE);
		return new_node(N_NIL);
	}
	Node *n = new_node(N_ATOM);
	n->len = s->len;
	n->s = g_string_free(s, FALSE);
	return n;
}

/* The rest of the line (and its literals) as a list of values. */
static Node *read_rest(Imap *im, GError **err)
{
	Node *l = new_node(N_LIST);
	for (;;) {
		skip_sp(im);
		if (peek(im) < 0)
			return l;
		Node *k = read_node(im, 0, err);
		if (!k) {
			node_free(l);
			return NULL;
		}
		g_ptr_array_add(l->kids, k);
	}
}

Node *imap_parse_string(const char *s, gsize len)
{
	/* for the tests: no literals */
	Imap im = {0};
	im.line = g_string_new_len(s, len);
	im.host = (char *)"test";
	Node *n = read_rest(&im, NULL);
	g_string_free(im.line, TRUE);
	return n;
}

/* ---- Commands ---- */

static void set_caps(Imap *im, const char *list)
{
	im->caps_gen++;
	g_ptr_array_set_size(im->caps, 0);
	gchar **w = g_strsplit(list, " ", -1);
	for (int i = 0; w[i]; i++)
		if (*w[i])
			g_ptr_array_add(im->caps, g_ascii_strup(w[i], -1));
	g_strfreev(w);
}

gboolean imap_has(Imap *im, const char *cap)
{
	for (guint i = 0; i < im->caps->len; i++)
		if (!g_ascii_strcasecmp(im->caps->pdata[i], cap))
			return TRUE;
	return FALSE;
}

const char *imap_tls_summary(Imap *im)
{
	return conn_tls_summary(im->c);
}

/* "[CODE args] text" at the line's position: handles the codes we care about. */
static void response_code(Imap *im, gboolean tagged_ok)
{
	skip_sp(im);
	if (peek(im) != '[')
		return;
	const char *s = im->line->str + im->pos + 1;
	const char *e = strchr(s, ']');
	if (!e)
		return;
	char *code = g_strndup(s, e - s);
	if (str_ncase_has_prefix(code, "CAPABILITY "))
		set_caps(im, code + 11);
	else if (str_ncase_has_prefix(code, "UIDVALIDITY "))
		im->uidvalidity = (guint32)g_ascii_strtoull(code + 12, NULL, 10);
	else if (str_ncase_has_prefix(code, "UIDNEXT "))
		im->uidnext = (guint32)g_ascii_strtoull(code + 8, NULL, 10);
	else if (str_ncase_has_prefix(code, "HIGHESTMODSEQ "))
		im->modseq = g_ascii_strtoull(code + 14, NULL, 10);
	else if (!g_ascii_strcasecmp(code, "READ-ONLY"))
		im->readonly = TRUE;
	if (tagged_ok) {
		g_free(im->code);
		im->code = code;
	} else {
		g_free(code);
	}
}

static void log_line(const char *dir, const char *line)
{
	if (!mail_debug)
		return;
	/* the first words only: never message text */
	char *cut = g_strndup(line, MIN(strlen(line), 72));
	char *brace = strchr(cut, '{');
	if (brace)
		brace[1] = 0;
	if (!strncmp(cut, "* ", 2) && strstr(cut, " FETCH ")) {
		char *f = strstr(cut, " FETCH ");
		f[6] = 0;
	}
	dbg("%s %s", dir, cut);
	g_free(cut);
}

/* "[ALERT] ..." about logging in: Gmail's "[ALERT] Application-specific password
 * required" and "[ALERT] Please log in via your web browser", and the like. */
static gboolean alert_about_login(const char *text)
{
	if (g_ascii_strncasecmp(text, "[ALERT]", 7))
		return FALSE;
	static const char *const WORDS[] = {
		"password", "credential", "log in", "login", "logon", "sign in", "signin", "sign-in",
		"authenticat", "application-specific", "web browser", "verif", "2-step", "two-step",
	};
	char *low = g_ascii_strdown(text + 7, -1);
	gboolean r = FALSE;
	for (gsize i = 0; i < G_N_ELEMENTS(WORDS) && !r; i++)
		r = strstr(low, WORDS[i]) != NULL;
	g_free(low);
	return r;
}

gboolean imap_refusal_is_auth(const char *text)
{
	return strstr(text, "[AUTHENTICATIONFAILED]") || alert_about_login(text);
}

/* Read answers until our tag's. Untagged ones update the state, then go to `on`. */
static gboolean finish(Imap *im, ImapUntagged on, gpointer user, GError **err)
{
	for (;;) {
		if (!next_line(im, err))
			return FALSE;
		const char *l = im->line->str;
		if (l[0] == '*' && l[1] == ' ') {
			log_line("S:", l);
			im->pos = 2;
			Node *first = read_node(im, 0, err);
			if (!first)
				return FALSE;
			const char *w = str(first);
			if (w && g_ascii_isdigit(w[0])) {
				guint32 n = (guint32)g_ascii_strtoull(w, NULL, 10);
				Node *kind = read_node(im, 0, err);
				if (!kind) {
					node_free(first);
					return FALSE;
				}
				const char *k = str(kind) ? str(kind) : "";
				if (!g_ascii_strcasecmp(k, "EXISTS"))
					im->exists = n, im->idle_changed = TRUE;
				else if (!g_ascii_strcasecmp(k, "EXPUNGE")) {
					im->expunged = im->idle_changed = TRUE;
					if (im->exists)
						im->exists--;
				}
				Node *rest = read_rest(im, err);
				if (!rest) {
					node_free(kind);
					node_free(first);
					return FALSE;
				}
				if (!g_ascii_strcasecmp(k, "FETCH"))
					im->idle_changed = TRUE;
				if (on)
					on(im, k, n, kid(rest, 0), user);
				node_free(rest);
				node_free(kind);
			} else if (w) {
				if (!g_ascii_strcasecmp(w, "OK") || !g_ascii_strcasecmp(w, "NO") || !g_ascii_strcasecmp(w, "BAD") ||
				    !g_ascii_strcasecmp(w, "PREAUTH")) {
					response_code(im, FALSE);
				} else if (!g_ascii_strcasecmp(w, "BYE")) {
					g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "%s ended the connection: %s", im->host, l + 6);
					node_free(first);
					return FALSE;
				} else if (!g_ascii_strcasecmp(w, "CAPABILITY")) {
					set_caps(im, l + 13);
				} else {
					if (!g_ascii_strcasecmp(w, "VANISHED"))
						im->expunged = im->idle_changed = TRUE;
					Node *rest = read_rest(im, err);
					if (!rest) {
						node_free(first);
						return FALSE;
					}
					if (on)
						on(im, w, 0, rest, user);
					node_free(rest);
				}
			}
			node_free(first);
			continue;
		}
		if (l[0] == '+') {
			/* a continuation we didn't ask for */
			continue;
		}
		log_line("S:", l);
		if (!strncmp(l, im->tagbuf, strlen(im->tagbuf)) && l[strlen(im->tagbuf)] == ' ') {
			const char *st = l + strlen(im->tagbuf) + 1;
			im->pos = st - l;
			if (!g_ascii_strncasecmp(st, "OK", 2)) {
				im->pos += 2;
				response_code(im, TRUE);
				return TRUE;
			}
			const char *text = st;
			while (*text && *text != ' ')
				text++;
			while (*text == ' ')
				text++;
			/* the server's own words, without its [CODE] */
			const char *say = text;
			if (*say == '[') {
				const char *e = strchr(say, ']');
				say = e ? e + 1 : say;
				while (*say == ' ')
					say++;
			}
			int code = MAIL_ERR_PROTO;
			if (strstr(text, "[AUTHENTICATIONFAILED]") || strstr(text, "[AUTHORIZATIONFAILED]") ||
			    strstr(text, "[EXPIRED]") || strstr(text, "[PRIVACYREQUIRED]") || alert_about_login(text))
				code = MAIL_ERR_AUTH;
			g_set_error(err, MAIL_ERROR, code, "%s", *say ? say : "The server refused.");
			return FALSE;
		}
		/* a line we don't understand: carry on */
	}
}

static const char *next_tag(Imap *im)
{
	g_snprintf(im->tagbuf, sizeof im->tagbuf, "G%04d", ++im->tag);
	return im->tagbuf;
}

static gboolean send_cmd(Imap *im, const char *cmd, gboolean secret, GError **err)
{
	next_tag(im);
	char *line = g_strdup_printf("%s %s\r\n", im->tagbuf, cmd);
	if (mail_debug) {
		if (secret) {
			char *verb = g_strndup(cmd, strcspn(cmd, " "));
			dbg("C: %s %s ***", im->tagbuf, verb);
			g_free(verb);
		} else {
			log_line("C:", line);
		}
	}
	gboolean ok = conn_write(im->c, line, strlen(line), err);
	memset(line, 0, strlen(line));
	g_free(line);
	return ok;
}

static gboolean cmd(Imap *im, ImapUntagged on, gpointer user, GError **err, const char *fmt, ...) G_GNUC_PRINTF(5, 6);
static gboolean cmd(Imap *im, ImapUntagged on, gpointer user, GError **err, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	char *c = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	gboolean ok = send_cmd(im, c, FALSE, err) && finish(im, on, user, err);
	g_free(c);
	return ok;
}

/* "prefix {N}" + data + suffix: waits for the server's go-ahead unless LITERAL+ lets
 * us send at once. */
static gboolean cmd_literal(Imap *im, const char *prefix, const char *data, gsize len, const char *suffix,
			    gboolean secret, ImapUntagged on, gpointer user, GError **err)
{
	gboolean plus = imap_has(im, "LITERAL+") || (len <= 4096 && imap_has(im, "LITERAL-"));
	char *head = g_strdup_printf("%s {%" G_GSIZE_FORMAT "%s}", prefix, len, plus ? "+" : "");
	gboolean ok = send_cmd(im, head, secret, err);
	g_free(head);
	if (!ok)
		return FALSE;
	if (!plus) {
		for (;;) {
			if (!next_line(im, err))
				return FALSE;
			if (im->line->str[0] == '+')
				break;
			if (!strncmp(im->line->str, im->tagbuf, strlen(im->tagbuf))) {
				g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s refused: %s", im->host, im->line->str);
				return FALSE;
			}
		}
	}
	if (!conn_write(im->c, data, len, err) || !conn_printf(im->c, err, "%s\r\n", suffix ? suffix : ""))
		return FALSE;
	return finish(im, on, user, err);
}

/* ---- Logging in ---- */

/* An access token (signed in with Google or Microsoft). XOAUTH2 is what both take and
 * what every mail program sends them; OAUTHBEARER, the standard, where a server offers
 * only that. A refused token comes back as a "+" challenge (JSON: Google's status
 * "401" for one that has run out or was revoked), answered with an empty response
 * (XOAUTH2) or ^A (OAUTHBEARER), and then the NO. */
static gboolean authenticate_bearer(Imap *im, const char *user, const char *token, GError **err)
{
	gboolean xo = imap_has(im, "AUTH=XOAUTH2"), ob = imap_has(im, "AUTH=OAUTHBEARER");
	if (!xo && !ob && cmd(im, NULL, NULL, NULL, "CAPABILITY")) {
		/* (a greeting's capabilities may leave the AUTH= ones out, as Yahoo's do) */
		xo = imap_has(im, "AUTH=XOAUTH2");
		ob = imap_has(im, "AUTH=OAUTHBEARER");
	}
	if (!xo && !ob) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_AUTH, "%s doesn’t take a sign-in token (no XOAUTH2 or OAUTHBEARER).", im->host);
		return FALSE;
	}
	char *raw = xo ? g_strdup_printf("user=%s\001auth=Bearer %s\001\001", user, token)
		       : g_strdup_printf("n,a=%s,\001host=%s\001port=%d\001auth=Bearer %s\001\001", user, im->host, im->port, token);
	char *b = g_base64_encode((guchar *)raw, strlen(raw));
	wipe_free(raw);
	const char *mech = xo ? "XOAUTH2" : "OAUTHBEARER";
	gboolean ok;
	GError *e = NULL;
	if (imap_has(im, "SASL-IR")) {
		char *c = g_strdup_printf("AUTHENTICATE %s %s", mech, b);
		ok = send_cmd(im, c, TRUE, &e);
		wipe_free(c);
	} else {
		char *c = g_strdup_printf("AUTHENTICATE %s", mech);
		ok = send_cmd(im, c, FALSE, &e) && next_line(im, &e);
		g_free(c);
		if (ok && im->line->str[0] == '+')
			ok = conn_printf(im->c, &e, "%s\r\n", b);
		else if (ok)
			im->have_line = TRUE;
	}
	wipe_free(b);
	if (ok)
		ok = next_line(im, &e);
	if (ok && im->line->str[0] == '+') {
		/* refused: what the server says why, for the log; then the NO */
		gsize n = 0;
		const char *ch = im->line->str + 1;
		while (*ch == ' ')
			ch++;
		guchar *j = *ch ? g_base64_decode(ch, &n) : NULL;
		char *js = j ? g_strndup((char *)j, n) : NULL;
		char *st = js ? oauth_json_get(js, "status") : NULL;
		dbg("%s: the sign-in token was refused (status %s)", im->host, st ? st : "?");
		g_free(st);
		g_free(js);
		g_free(j);
		ok = conn_printf(im->c, &e, "%s\r\n", xo ? "" : "AQ==");
		if (ok && !finish(im, NULL, NULL, &e))
			ok = FALSE;
		else if (ok) {
			g_set_error(&e, MAIL_ERROR, MAIL_ERR_AUTH, "%s refused the sign-in token.", im->host);
			ok = FALSE;
		}
	} else if (ok) {
		im->have_line = TRUE;
		ok = finish(im, NULL, NULL, &e);
	}
	if (!ok) {
		if (e && e->domain == MAIL_ERROR && e->code == MAIL_ERR_PROTO)
			e->code = MAIL_ERR_AUTH;
		g_propagate_error(err, e);
	}
	return ok;
}

static gboolean authenticate(Imap *im, const char *user, const char *pass, GError **err)
{
	if (imap_has(im, "LOGINDISABLED") && !imap_has(im, "AUTH=PLAIN")) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_AUTH, "%s won’t accept a password here.", im->host);
		return FALSE;
	}
	gboolean ok;
	GError *e = NULL;
	if (imap_has(im, "AUTH=PLAIN")) {
		gsize ul = strlen(user), pl = strlen(pass);
		char *raw = g_malloc(ul + pl + 2);
		raw[0] = 0;
		memcpy(raw + 1, user, ul);
		raw[ul + 1] = 0;
		memcpy(raw + ul + 2, pass, pl);
		char *b = g_base64_encode((guchar *)raw, ul + pl + 2);
		memset(raw, 0, ul + pl + 2);
		g_free(raw);
		if (imap_has(im, "SASL-IR")) {
			char *c = g_strdup_printf("AUTHENTICATE PLAIN %s", b);
			ok = send_cmd(im, c, TRUE, &e) && finish(im, NULL, NULL, &e);
			wipe_free(c);
		} else {
			ok = send_cmd(im, "AUTHENTICATE PLAIN", FALSE, &e);
			if (ok) {
				ok = next_line(im, &e);
				if (ok && im->line->str[0] == '+')
					ok = conn_printf(im->c, &e, "%s\r\n", b) && finish(im, NULL, NULL, &e);
				else if (ok) {
					g_set_error(&e, MAIL_ERROR, MAIL_ERR_AUTH, "%s refused to log in.", im->host);
					ok = FALSE;
				}
			}
		}
		wipe_free(b);
	} else {
		/* LOGIN, with literals if the name or password need them */
		gboolean lit = strpbrk(user, "\"\\{}") || strpbrk(pass, "\"\\{}") || str_has_8bit(pass, -1) || str_has_8bit(user, -1);
		if (!lit) {
			char *qu = imap_quote(user), *qp = imap_quote(pass);
			char *c = g_strdup_printf("LOGIN %s %s", qu, qp);
			ok = send_cmd(im, c, TRUE, &e) && finish(im, NULL, NULL, &e);
			wipe_free(c);
			wipe_free(qp);
			g_free(qu);
		} else {
			/* LOGIN {u}\r\nuser {p}\r\npass: done as two literals */
			char *qu = imap_quote(user);
			gboolean plus = imap_has(im, "LITERAL+");
			char *c = g_strdup_printf("LOGIN %s {%zu%s}", qu, strlen(pass), plus ? "+" : "");
			ok = send_cmd(im, c, TRUE, &e);
			g_free(c);
			g_free(qu);
			if (ok && !plus) {
				ok = next_line(im, &e) && im->line->str[0] == '+';
				if (!ok && !e)
					g_set_error(&e, MAIL_ERROR, MAIL_ERR_AUTH, "%s refused to log in.", im->host);
			}
			if (ok)
				ok = conn_write(im->c, pass, strlen(pass), &e) && conn_write(im->c, "\r\n", 2, &e) &&
				     finish(im, NULL, NULL, &e);
		}
	}
	if (!ok) {
		if (e && e->domain == MAIL_ERROR && e->code == MAIL_ERR_PROTO)
			e->code = MAIL_ERR_AUTH;
		g_propagate_error(err, e);
	}
	return ok;
}

Imap *imap_connect(const char *host, int port, gboolean tls, const char *user, const char *pass, gboolean bearer,
		   GError **err)
{
	Imap *im = g_new0(Imap, 1);
	im->line = g_string_new(NULL);
	im->caps = g_ptr_array_new_with_free_func(g_free);
	im->host = g_strdup(host);
	im->port = port;
	im->c = conn_open(host, port, tls, 60, err);
	if (!im->c)
		goto fail;
	if (!next_line(im, err))
		goto fail;
	log_line("S:", im->line->str);
	if (!g_ascii_strncasecmp(im->line->str, "* BYE", 5) || g_ascii_strncasecmp(im->line->str, "* ", 2)) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "%s isn’t taking connections: %s", host, im->line->str);
		goto fail;
	}
	gboolean preauth = !g_ascii_strncasecmp(im->line->str, "* PREAUTH", 9);
	im->pos = 4;
	response_code(im, FALSE);
	if (!tls) {
		/* STARTTLS, or nothing. Anything said before TLS is forgotten after it. */
		if (preauth) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_TLS, "%s logged in before TLS could start; Mail won’t use it.", host);
			goto fail;
		}
		if (!im->caps->len && !cmd(im, NULL, NULL, err, "CAPABILITY"))
			goto fail;
		if (!imap_has(im, "STARTTLS")) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_TLS,
				    "%s doesn’t offer a secure connection on port %d (no STARTTLS). Mail only connects securely.", host, port);
			goto fail;
		}
		if (!cmd(im, NULL, NULL, err, "STARTTLS") || !conn_starttls(im->c, err))
			goto fail;
		g_ptr_array_set_size(im->caps, 0);
		if (!cmd(im, NULL, NULL, err, "CAPABILITY"))
			goto fail;
	} else if (!im->caps->len && !cmd(im, NULL, NULL, err, "CAPABILITY")) {
		goto fail;
	}
	if (!preauth) {
		if (!pass) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_NO_PASSWORD, "No password.");
			goto fail;
		}
		/* (the capabilities before logging in choose how; after it, they may be more) */
		guint gen = im->caps_gen;
		if (!(bearer ? authenticate_bearer(im, user, pass, err) : authenticate(im, user, pass, err)))
			goto fail;
		if (im->caps_gen == gen) {
			g_ptr_array_set_size(im->caps, 0);
			if (!cmd(im, NULL, NULL, err, "CAPABILITY"))
				goto fail;
		}
	}
	if (imap_has(im, "ENABLE") && imap_has(im, "CONDSTORE"))
		cmd(im, NULL, NULL, NULL, "ENABLE CONDSTORE");
	return im;
fail:
	imap_close(im);
	return NULL;
}

void imap_close(Imap *im)
{
	if (!im)
		return;
	if (im->c && !conn_woken(im->c)) {
		/* a polite goodbye, without waiting long for the answer */
		send_cmd(im, "LOGOUT", FALSE, NULL);
	}
	conn_close(im->c);
	g_string_free(im->line, TRUE);
	g_ptr_array_free(im->caps, TRUE);
	g_free(im->selected);
	g_free(im->code);
	g_free(im->host);
	g_free(im);
}

void imap_wake(Imap *im)
{
	if (im)
		conn_wake(im->c);
}

/* ---- Folders ---- */

static int role_from_flags(Node *flags)
{
	for (guint i = 0; flags && flags->t == N_LIST && i < flags->kids->len; i++) {
		const char *f = str(flags->kids->pdata[i]);
		if (!f)
			continue;
		if (!g_ascii_strcasecmp(f, "\\Sent")) return ROLE_SENT;
		if (!g_ascii_strcasecmp(f, "\\Drafts")) return ROLE_DRAFTS;
		if (!g_ascii_strcasecmp(f, "\\Trash")) return ROLE_TRASH;
		if (!g_ascii_strcasecmp(f, "\\Junk")) return ROLE_JUNK;
		if (!g_ascii_strcasecmp(f, "\\Archive")) return ROLE_ARCHIVE;
		if (!g_ascii_strcasecmp(f, "\\All")) return ROLE_ALL;
		if (!g_ascii_strcasecmp(f, "\\Flagged")) return ROLE_FLAGGED;
	}
	return ROLE_NONE;
}

static int role_from_name(const char *leaf)
{
	static const struct { const char *name; int role; } R[] = {
		{"Sent", ROLE_SENT}, {"Sent Items", ROLE_SENT}, {"Sent Messages", ROLE_SENT}, {"Sent Mail", ROLE_SENT},
		{"Drafts", ROLE_DRAFTS}, {"Draft", ROLE_DRAFTS},
		{"Trash", ROLE_TRASH}, {"Deleted Items", ROLE_TRASH}, {"Deleted Messages", ROLE_TRASH}, {"Bin", ROLE_TRASH},
		{"Junk", ROLE_JUNK}, {"Spam", ROLE_JUNK}, {"Junk E-mail", ROLE_JUNK}, {"Junk Email", ROLE_JUNK}, {"Bulk Mail", ROLE_JUNK},
		{"Archive", ROLE_ARCHIVE}, {"Archives", ROLE_ARCHIVE},
	};
	for (gsize i = 0; i < G_N_ELEMENTS(R); i++)
		if (!g_ascii_strcasecmp(leaf, R[i].name))
			return R[i].role;
	return ROLE_NONE;
}

static ImapFolder *find_folder(GPtrArray *out, const char *path)
{
	for (guint i = 0; i < out->len; i++) {
		ImapFolder *f = out->pdata[i];
		if (!strcmp(f->path, path) || (!g_ascii_strcasecmp(path, "INBOX") && !g_ascii_strcasecmp(f->path, "INBOX")))
			return f;
	}
	return NULL;
}

static void on_list(Imap *im, const char *kind, guint32 n, Node *data, gpointer user)
{
	(void)im;
	(void)n;
	GPtrArray *out = user;
	if (!g_ascii_strcasecmp(kind, "LIST")) {
		Node *flags = kid(data, 0), *delim = kid(data, 1), *name = kid(data, 2);
		const char *path = str(name);
		if (!path || !*path || out->len > 2000)
			return;
		ImapFolder *f = g_new0(ImapFolder, 1);
		f->path = g_strdup(path);
		f->delim = str(delim) && *str(delim) ? str(delim)[0] : 0;
		f->unseen = f->total = -1;
		for (guint i = 0; flags && flags->t == N_LIST && i < flags->kids->len; i++) {
			const char *fl = str(flags->kids->pdata[i]);
			if (fl && (!g_ascii_strcasecmp(fl, "\\Noselect") || !g_ascii_strcasecmp(fl, "\\NonExistent")))
				f->flags |= FOLDER_NOSELECT;
			if (fl && !g_ascii_strcasecmp(fl, "\\HasChildren"))
				f->flags |= FOLDER_HASCHILDREN;
		}
		char *display = mutf7_decode(path);
		const char *leaf = f->delim && strrchr(display, f->delim) ? strrchr(display, f->delim) + 1 : display;
		if (!g_ascii_strcasecmp(path, "INBOX")) {
			f->role = ROLE_INBOX;
			f->name = g_strdup("Inbox");
		} else {
			f->role = role_from_flags(flags);
			if (!f->role)
				f->role = role_from_name(leaf);
			f->name = g_strdup(leaf);
		}
		g_free(display);
		g_ptr_array_add(out, f);
	} else if (!g_ascii_strcasecmp(kind, "STATUS")) {
		ImapFolder *f = str(kid(data, 0)) ? find_folder(out, str(kid(data, 0))) : NULL;
		Node *items = kid(data, 1);
		for (guint i = 0; f && items && items->t == N_LIST && i + 1 < items->kids->len; i += 2) {
			const char *k = str(items->kids->pdata[i]);
			int v = (int)num(items->kids->pdata[i + 1]);
			if (k && !g_ascii_strcasecmp(k, "MESSAGES"))
				f->total = v;
			else if (k && !g_ascii_strcasecmp(k, "UNSEEN"))
				f->unseen = v;
		}
	}
}

static void imap_folder_free(gpointer p)
{
	ImapFolder *f = p;
	g_free(f->path);
	g_free(f->name);
	g_free(f);
}

gboolean imap_list(Imap *im, GPtrArray *out, GError **err)
{
	g_ptr_array_set_free_func(out, imap_folder_free);
	gboolean ext = imap_has(im, "LIST-EXTENDED");
	gboolean ok;
	if (ext && imap_has(im, "LIST-STATUS"))
		ok = cmd(im, on_list, out, err, "LIST \"\" \"*\" RETURN (%sSTATUS (MESSAGES UNSEEN))",
			 imap_has(im, "SPECIAL-USE") ? "SPECIAL-USE " : "");
	else if (ext && imap_has(im, "SPECIAL-USE"))
		ok = cmd(im, on_list, out, err, "LIST \"\" \"*\" RETURN (SPECIAL-USE)");
	else
		ok = cmd(im, on_list, out, err, "LIST \"\" \"*\"");
	if (!ok)
		return FALSE;
	/* INBOX is always there, even if the server forgot to say */
	if (!find_folder(out, "INBOX")) {
		ImapFolder *f = g_new0(ImapFolder, 1);
		f->path = g_strdup("INBOX");
		f->name = g_strdup("Inbox");
		f->role = ROLE_INBOX;
		f->unseen = f->total = -1;
		g_ptr_array_insert(out, 0, f);
	}
	/* one folder per role: the first that claims it */
	for (int r = ROLE_INBOX; r <= ROLE_FLAGGED; r++) {
		gboolean seen = FALSE;
		for (guint i = 0; i < out->len; i++) {
			ImapFolder *f = out->pdata[i];
			if (f->role != r)
				continue;
			if (seen)
				f->role = ROLE_NONE;
			seen = TRUE;
		}
	}
	return TRUE;
}

gboolean imap_status(Imap *im, ImapFolder *f, GError **err)
{
	GPtrArray *one = g_ptr_array_new();
	g_ptr_array_add(one, f);
	char *q = imap_quote(f->path);
	gboolean ok = cmd(im, on_list, one, err, "STATUS %s (MESSAGES UNSEEN)", q);
	g_free(q);
	g_ptr_array_free(one, TRUE);
	return ok;
}

gboolean imap_select(Imap *im, const char *path, gboolean readonly, ImapSelected *out, GError **err)
{
	im->exists = im->uidvalidity = im->uidnext = 0;
	im->modseq = 0;
	im->readonly = readonly;
	im->expunged = FALSE;
	g_clear_pointer(&im->selected, g_free);
	char *q = imap_quote(path);
	gboolean ok = cmd(im, NULL, NULL, err, "%s %s%s", readonly ? "EXAMINE" : "SELECT", q,
			  imap_has(im, "CONDSTORE") ? " (CONDSTORE)" : "");
	g_free(q);
	if (!ok)
		return FALSE;
	if (im->code && !g_ascii_strcasecmp(im->code, "READ-ONLY"))
		im->readonly = TRUE;
	im->selected = g_strdup(path);
	im->expunged = FALSE;
	if (out) {
		out->exists = im->exists;
		out->uidvalidity = im->uidvalidity;
		out->uidnext = im->uidnext;
		out->modseq = im->modseq;
		out->readonly = im->readonly;
	}
	return TRUE;
}

const char *imap_selected(Imap *im)
{
	return im->selected;
}

gboolean imap_had_expunge(Imap *im)
{
	gboolean e = im->expunged;
	im->expunged = FALSE;
	return e;
}

/* ---- Search ---- */

static void add_set(GArray *uids, const char *set)
{
	gchar **parts = g_strsplit(set, ",", -1);
	for (int i = 0; parts[i]; i++) {
		guint32 a = 0, b = 0;
		char *colon = strchr(parts[i], ':');
		a = (guint32)g_ascii_strtoull(parts[i], NULL, 10);
		b = colon ? (guint32)g_ascii_strtoull(colon + 1, NULL, 10) : a;
		if (a > b) {
			guint32 t = a;
			a = b;
			b = t;
		}
		for (guint64 u = a; u <= b && a && uids->len < 5000000; u++) {
			guint32 v = (guint32)u;
			g_array_append_val(uids, v);
		}
	}
	g_strfreev(parts);
}

static void on_search(Imap *im, const char *kind, guint32 n, Node *data, gpointer user)
{
	(void)im;
	(void)n;
	GArray *uids = user;
	if (!g_ascii_strcasecmp(kind, "SEARCH")) {
		for (guint i = 0; data && i < data->kids->len; i++) {
			const char *s = str(data->kids->pdata[i]);
			if (s && g_ascii_isdigit(s[0])) {
				guint32 v = (guint32)g_ascii_strtoull(s, NULL, 10);
				g_array_append_val(uids, v);
			}
		}
	} else if (!g_ascii_strcasecmp(kind, "ESEARCH")) {
		for (guint i = 0; data && i + 1 < data->kids->len; i++) {
			const char *s = str(data->kids->pdata[i]);
			if (s && !g_ascii_strcasecmp(s, "ALL") && str(data->kids->pdata[i + 1]))
				add_set(uids, str(data->kids->pdata[i + 1]));
		}
	}
}

static int cmp_u32(gconstpointer a, gconstpointer b)
{
	guint32 x = *(const guint32 *)a, y = *(const guint32 *)b;
	return x < y ? -1 : x > y;
}

gboolean imap_uid_search(Imap *im, const char *criteria, GArray *uids, GError **err)
{
	gboolean ok;
	if (str_has_8bit(criteria, -1)) {
		/* "TEXT <words>": the words as a literal, in UTF-8 */
		const char *sp = strchr(criteria, ' ');
		char *key = g_strndup(criteria, sp ? sp - criteria : (gssize)strlen(criteria));
		const char *val = sp ? sp + 1 : "";
		char *prefix = g_strdup_printf("UID SEARCH %sCHARSET UTF-8 %s", imap_has(im, "ESEARCH") ? "RETURN (ALL) " : "", key);
		ok = cmd_literal(im, prefix, val, strlen(val), "", FALSE, on_search, uids, err);
		g_free(prefix);
		g_free(key);
	} else {
		ok = cmd(im, on_search, uids, err, "UID SEARCH %s%s", imap_has(im, "ESEARCH") ? "RETURN (ALL) " : "", criteria);
	}
	if (ok)
		g_array_sort(uids, cmp_u32);
	return ok;
}

char *uidset_from_array(const guint32 *u, guint n)
{
	GString *o = g_string_new(NULL);
	for (guint i = 0; i < n;) {
		guint j = i;
		while (j + 1 < n && u[j + 1] == u[j] + 1)
			j++;
		if (o->len)
			g_string_append_c(o, ',');
		if (j > i)
			g_string_append_printf(o, "%u:%u", u[i], u[j]);
		else
			g_string_append_printf(o, "%u", u[i]);
		i = j + 1;
	}
	return g_string_free(o, FALSE);
}

/* ---- Flags ---- */

int flags_from_node(Node *list)
{
	int f = 0;
	for (guint i = 0; list && list->t == N_LIST && i < list->kids->len; i++) {
		const char *s = str(list->kids->pdata[i]);
		if (!s) continue;
		if (!g_ascii_strcasecmp(s, "\\Seen")) f |= F_SEEN;
		else if (!g_ascii_strcasecmp(s, "\\Answered")) f |= F_ANSWERED;
		else if (!g_ascii_strcasecmp(s, "\\Flagged")) f |= F_FLAGGED;
		else if (!g_ascii_strcasecmp(s, "\\Deleted")) f |= F_DELETED;
		else if (!g_ascii_strcasecmp(s, "\\Draft")) f |= F_DRAFT;
		else if (!g_ascii_strcasecmp(s, "$Forwarded")) f |= F_FORWARDED;
		else if (!g_ascii_strcasecmp(s, "$Junk") || !g_ascii_strcasecmp(s, "Junk")) f |= F_JUNK;
	}
	return f;
}

char *flags_to_imap(int f)
{
	GString *o = g_string_new("(");
	static const struct { int bit; const char *name; } N[] = {
		{F_SEEN, "\\Seen"}, {F_ANSWERED, "\\Answered"}, {F_FLAGGED, "\\Flagged"}, {F_DELETED, "\\Deleted"},
		{F_DRAFT, "\\Draft"}, {F_FORWARDED, "$Forwarded"}, {F_JUNK, "$Junk"},
	};
	for (gsize i = 0; i < G_N_ELEMENTS(N); i++)
		if (f & N[i].bit)
			g_string_append_printf(o, "%s%s", o->len > 1 ? " " : "", N[i].name);
	g_string_append_c(o, ')');
	return g_string_free(o, FALSE);
}

/* ---- Fetching ---- */

void imap_header_free(ImapHeader *h)
{
	if (!h)
		return;
	g_free(h->from_name);
	g_free(h->from_addr);
	g_free(h->to_list);
	g_free(h->cc_list);
	g_free(h->reply_to);
	g_free(h->subject);
	g_free(h->msgid);
	g_free(h->in_reply_to);
	g_free(h->refs);
	g_free(h->preview);
	g_free(h->text_section);
	g_free(h->text_encoding);
	g_free(h->text_charset);
	g_free(h);
}

static gint64 parse_internaldate(const char *s)
{
	int d, y, hh, mm, ss, tz;
	char mon[4] = "", sign = '+';
	if (!s || sscanf(s, " %d-%3s-%d %d:%d:%d %c%d", &d, mon, &y, &hh, &mm, &ss, &sign, &tz) != 8)
		return 0;
	char buf[64];
	g_snprintf(buf, sizeof buf, "%d %s %d %02d:%02d:%02d %c%04d", d, mon, y, hh, mm, ss, sign, tz);
	return parse_rfc5322_date(buf);
}

/* An envelope's address list as "Name <a@b>, ..."; the first's name and address. */
static char *env_addrs(Node *list, char **first_name, char **first_addr)
{
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)addr_free);
	for (guint i = 0; list && list->t == N_LIST && i < list->kids->len && a->len < 500; i++) {
		Node *e = list->kids->pdata[i];
		const char *mbox = str(kid(e, 2)), *host = str(kid(e, 3));
		if (!mbox || !host)
			continue;   /* a group's start or end */
		Addr *ad = g_new0(Addr, 1);
		char *raw = g_strdup_printf("%s@%s", mbox, host);
		ad->addr = g_utf8_validate(raw, -1, NULL) ? raw : (charset_to_utf8(raw, -1, NULL));
		if (ad->addr != raw)
			g_free(raw);
		if (str(kid(e, 0)) && *str(kid(e, 0))) {
			ad->name = rfc2047_decode(str(kid(e, 0)));
			g_strstrip(ad->name);
			if (!*ad->name)
				g_clear_pointer(&ad->name, g_free);
		}
		g_ptr_array_add(a, ad);
	}
	if (a->len && first_addr) {
		Addr *f = a->pdata[0];
		*first_addr = g_strdup(f->addr);
		if (first_name)
			*first_name = g_strdup(f->name);
	}
	char *r = a->len ? addr_list_format(a) : NULL;
	g_ptr_array_free(a, TRUE);
	return r;
}

typedef struct {
	gboolean attach;
	char *section, *encoding, *charset;
	gboolean html;
} Structure;

static void walk_structure(Node *b, const char *prefix, int depth, Structure *st)
{
	if (!b || b->t != N_LIST || !b->kids->len || depth > 20)
		return;
	if (kid(b, 0)->t == N_LIST) {
		/* multipart: the parts, then the subtype */
		for (guint i = 0; i < b->kids->len; i++) {
			Node *k = b->kids->pdata[i];
			if (k->t != N_LIST)
				break;
			char *sec = *prefix ? g_strdup_printf("%s.%u", prefix, i + 1) : g_strdup_printf("%u", i + 1);
			walk_structure(k, sec, depth + 1, st);
			g_free(sec);
		}
		return;
	}
	const char *type = str(kid(b, 0)), *sub = str(kid(b, 1));
	Node *params = kid(b, 2);
	const char *enc = str(kid(b, 5));
	gboolean is_text = type && !g_ascii_strcasecmp(type, "TEXT");
	gboolean is_msg = type && sub && !g_ascii_strcasecmp(type, "MESSAGE") && !g_ascii_strcasecmp(sub, "RFC822");
	/* the disposition is after the type-specific fields */
	guint dpos = is_text ? 9 : is_msg ? 11 : 8;
	Node *disp = kid(b, dpos);
	const char *dtype = disp && disp->t == N_LIST ? str(kid(disp, 0)) : NULL;
	gboolean named = FALSE;
	const char *charset = NULL;
	for (guint i = 0; params && params->t == N_LIST && i + 1 < params->kids->len; i += 2) {
		const char *k = str(params->kids->pdata[i]);
		if (k && (!g_ascii_strcasecmp(k, "NAME") || !g_ascii_strncasecmp(k, "NAME*", 5)))
			named = TRUE;
		if (k && !g_ascii_strcasecmp(k, "CHARSET"))
			charset = str(params->kids->pdata[i + 1]);
	}
	gboolean disp_attach = dtype && !g_ascii_strcasecmp(dtype, "ATTACHMENT");
	gboolean disp_inline = dtype && !g_ascii_strcasecmp(dtype, "INLINE");
	gboolean image = type && !g_ascii_strcasecmp(type, "IMAGE");
	gboolean signature = sub && (!g_ascii_strcasecmp(sub, "PKCS7-SIGNATURE") || !g_ascii_strcasecmp(sub, "X-PKCS7-SIGNATURE") ||
				     !g_ascii_strcasecmp(sub, "PGP-SIGNATURE"));
	/* pictures inside an HTML message (with a Content-ID, or inline) and signatures
	 * aren't attachments people look for */
	gboolean attachment = disp_attach || is_msg || (is_text && named) ||
			      (!is_text && !signature && !(image && (str(kid(b, 3)) || disp_inline)));
	if (attachment)
		st->attach = TRUE;
	else if (is_text && sub && (!g_ascii_strcasecmp(sub, "PLAIN") || !g_ascii_strcasecmp(sub, "HTML"))) {
		gboolean html = !g_ascii_strcasecmp(sub, "HTML");
		if (!st->section || (st->html && !html)) {
			g_free(st->section);
			g_free(st->encoding);
			g_free(st->charset);
			st->section = g_strdup(*prefix ? prefix : "1");
			st->encoding = g_ascii_strdown(enc ? enc : "7bit", -1);
			st->charset = g_strdup(charset);
			st->html = html;
		}
	}
}

static Node *item(Node *data, const char *name, gboolean prefix)
{
	for (guint i = 0; data && data->t == N_LIST && i + 1 < data->kids->len; i += 2) {
		const char *k = str(data->kids->pdata[i]);
		if (k && (prefix ? !g_ascii_strncasecmp(k, name, strlen(name)) : !g_ascii_strcasecmp(k, name)))
			return data->kids->pdata[i + 1];
	}
	return NULL;
}

static void on_headers(Imap *im, const char *kind, guint32 n, Node *data, gpointer user)
{
	(void)im;
	(void)n;
	if (g_ascii_strcasecmp(kind, "FETCH") || !data)
		return;
	GPtrArray *out = user;
	Node *u = item(data, "UID", FALSE);
	Node *env = item(data, "ENVELOPE", FALSE);
	if (!u || !env)
		return;
	ImapHeader *h = g_new0(ImapHeader, 1);
	h->uid = (guint32)num(u);
	h->flags = flags_from_node(item(data, "FLAGS", FALSE));
	h->size = (gint64)num(item(data, "RFC822.SIZE", FALSE));
	h->date = parse_internaldate(str(item(data, "INTERNALDATE", FALSE)));
	if (!h->date)
		h->date = parse_rfc5322_date(str(kid(env, 0)));
	h->subject = str(kid(env, 1)) ? rfc2047_decode(str(kid(env, 1))) : g_strdup("");
	char *fn = NULL, *fa = NULL;
	char *from = env_addrs(kid(env, 2), &fn, &fa);
	g_free(from);
	h->from_name = fn;
	h->from_addr = fa;
	h->reply_to = env_addrs(kid(env, 4), NULL, NULL);
	h->to_list = env_addrs(kid(env, 5), NULL, NULL);
	h->cc_list = env_addrs(kid(env, 6), NULL, NULL);
	h->in_reply_to = str(kid(env, 8)) ? str_squash(str(kid(env, 8))) : NULL;
	h->msgid = str(kid(env, 9)) ? str_squash(str(kid(env, 9))) : NULL;
	Node *refs = item(data, "BODY[HEADER.FIELDS", TRUE);
	if (refs && str(refs)) {
		char *r = mime_header(str(refs), refs->len, "References");
		if (r) {
			h->refs = str_squash(r);
			g_free(r);
		}
	}
	Node *pv = item(data, "PREVIEW", FALSE);
	if (!pv)
		pv = item(data, "SNIPPET", FALSE);
	if (pv && pv->t == N_LIST)
		pv = kid(pv, 1);      /* SNIPPET (FUZZY "text") */
	if (pv && str(pv)) {
		char *t = charset_to_utf8(str(pv), pv->len, "utf-8");
		h->preview = make_preview(t, 220);
		g_free(t);
	}
	Structure st = {0};
	walk_structure(item(data, "BODYSTRUCTURE", FALSE), "", 0, &st);
	h->attach = st.attach;
	h->text_section = st.section;
	h->text_encoding = st.encoding;
	h->text_charset = st.charset;
	h->text_html = st.html;
	g_ptr_array_add(out, h);
}

gboolean imap_fetch_headers(Imap *im, const char *uidset, gboolean want_preview, GPtrArray *out, GError **err)
{
	const char *pv = "";
	if (want_preview && !g_getenv("G4_MAIL_NO_PREVIEW")) {
		if (imap_has(im, "PREVIEW"))
			pv = " PREVIEW";
		else if (imap_has(im, "PREVIEW=FUZZY"))
			pv = " PREVIEW (LAZY)";
		else if (imap_has(im, "SNIPPET=FUZZY"))
			pv = " SNIPPET (FUZZY)";
	}
	return cmd(im, on_headers, out, err,
		   "UID FETCH %s (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE BODYSTRUCTURE BODY.PEEK[HEADER.FIELDS (REFERENCES)]%s)",
		   uidset, pv);
}

typedef struct {
	GHashTable *map;
	const char *key;
} PartialCtx;

static void on_partial(Imap *im, const char *kind, guint32 n, Node *data, gpointer user)
{
	(void)im;
	(void)n;
	PartialCtx *pc = user;
	if (g_ascii_strcasecmp(kind, "FETCH"))
		return;
	Node *u = item(data, "UID", FALSE);
	Node *b = item(data, pc->key, TRUE);
	if (u && b && b->t == N_STRING)
		g_hash_table_insert(pc->map, GUINT_TO_POINTER((guint)num(u)), g_bytes_new(b->s, b->len));
}

gboolean imap_fetch_partial(Imap *im, const char *uidset, const char *section, int bytes, GHashTable *out, GError **err)
{
	char *key = g_strdup_printf("BODY[%s]", section);
	PartialCtx pc = {out, key};
	gboolean ok = cmd(im, on_partial, &pc, err, "UID FETCH %s (UID BODY.PEEK[%s]<0.%d>)", uidset, section, bytes);
	g_free(key);
	return ok;
}

typedef struct {
	GArray *uids, *flags;
	guint64 modseq;
} FlagsCtx;

static void on_flags(Imap *im, const char *kind, guint32 n, Node *data, gpointer user)
{
	(void)im;
	(void)n;
	FlagsCtx *fc = user;
	if (g_ascii_strcasecmp(kind, "FETCH"))
		return;
	Node *u = item(data, "UID", FALSE), *f = item(data, "FLAGS", FALSE), *m = item(data, "MODSEQ", FALSE);
	if (!u || !f)
		return;
	guint32 uid = (guint32)num(u);
	int fl = flags_from_node(f);
	g_array_append_val(fc->uids, uid);
	g_array_append_val(fc->flags, fl);
	if (m && m->t == N_LIST) {
		guint64 ms = num(kid(m, 0));
		if (ms > fc->modseq)
			fc->modseq = ms;
	}
}

gboolean imap_fetch_flags(Imap *im, const char *uidset, guint64 since, GArray *uids, GArray *flags, guint64 *modseq,
			  GError **err)
{
	FlagsCtx fc = {uids, flags, 0};
	gboolean ok;
	if (since && imap_has(im, "CONDSTORE"))
		ok = cmd(im, on_flags, &fc, err, "UID FETCH %s (UID FLAGS) (CHANGEDSINCE %" G_GUINT64_FORMAT ")", uidset, since);
	else
		ok = cmd(im, on_flags, &fc, err, "UID FETCH %s (UID FLAGS)", uidset);
	if (modseq)
		*modseq = MAX(fc.modseq, im->modseq);
	return ok;
}

typedef struct {
	guint32 uid;
	GBytes *data;
} WholeCtx;

static void on_whole(Imap *im, const char *kind, guint32 n, Node *data, gpointer user)
{
	(void)im;
	(void)n;
	WholeCtx *wc = user;
	if (g_ascii_strcasecmp(kind, "FETCH"))
		return;
	Node *u = item(data, "UID", FALSE), *b = item(data, "BODY[]", FALSE);
	if (u && b && num(u) == wc->uid && !wc->data)
		wc->data = b->t == N_STRING ? g_bytes_new(b->s, b->len) : g_bytes_new("", 0);
}

GBytes *imap_fetch_message(Imap *im, guint32 uid, GError **err)
{
	WholeCtx wc = {uid, NULL};
	if (!cmd(im, on_whole, &wc, err, "UID FETCH %u (UID BODY.PEEK[])", uid)) {
		if (wc.data)
			g_bytes_unref(wc.data);
		return NULL;
	}
	if (!wc.data)
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "The message is no longer on the server.");
	return wc.data;
}

/* ---- Changing things ---- */

gboolean imap_store(Imap *im, const char *uidset, gboolean add, int flags, GError **err)
{
	char *f = flags_to_imap(flags);
	gboolean ok = cmd(im, NULL, NULL, err, "UID STORE %s %cFLAGS.SILENT %s", uidset, add ? '+' : '-', f);
	g_free(f);
	return ok;
}

gboolean imap_expunge_uids(Imap *im, const char *uidset, GError **err)
{
	if (!imap_store(im, uidset, TRUE, F_DELETED, err))
		return FALSE;
	if (imap_has(im, "UIDPLUS"))
		return cmd(im, NULL, NULL, err, "UID EXPUNGE %s", uidset);
	return cmd(im, NULL, NULL, err, "EXPUNGE");
}

gboolean imap_move(Imap *im, const char *uidset, const char *dest, GError **err)
{
	char *q = imap_quote(dest);
	gboolean ok;
	if (imap_has(im, "MOVE"))
		ok = cmd(im, NULL, NULL, err, "UID MOVE %s %s", uidset, q);
	else
		ok = cmd(im, NULL, NULL, err, "UID COPY %s %s", uidset, q) && imap_expunge_uids(im, uidset, err);
	g_free(q);
	return ok;
}

gboolean imap_append(Imap *im, const char *path, int flags, GBytes *msg, guint32 *new_uid, GError **err)
{
	char *q = imap_quote(path), *f = flags_to_imap(flags);
	char *prefix = g_strdup_printf("APPEND %s %s", q, f);
	gsize n;
	const char *d = g_bytes_get_data(msg, &n);
	gboolean ok = cmd_literal(im, prefix, d, n, "", FALSE, NULL, NULL, err);
	if (ok && new_uid) {
		*new_uid = 0;
		if (im->code && str_ncase_has_prefix(im->code, "APPENDUID ")) {
			const char *sp = strchr(im->code + 10, ' ');
			if (sp)
				*new_uid = (guint32)g_ascii_strtoull(sp + 1, NULL, 10);
		}
	}
	g_free(prefix);
	g_free(q);
	g_free(f);
	return ok;
}

gboolean imap_noop(Imap *im, GError **err)
{
	return cmd(im, NULL, NULL, err, "NOOP");
}

gboolean imap_idle(Imap *im, int max_s, gboolean *changed, GError **err)
{
	*changed = FALSE;
	if (!imap_has(im, "IDLE")) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "No IDLE.");
		return FALSE;
	}
	if (!send_cmd(im, "IDLE", FALSE, err))
		return FALSE;
	if (!next_line(im, err))
		return FALSE;
	if (im->line->str[0] != '+') {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s won’t IDLE: %s", im->host, im->line->str);
		return FALSE;
	}
	im->idle_changed = FALSE;
	gint64 until = g_get_monotonic_time() + (gint64)max_s * G_USEC_PER_SEC;
	for (;;) {
		gint64 left = (until - g_get_monotonic_time()) / 1000;
		if (left <= 0)
			break;
		GError *e = NULL;
		if (!conn_read_line(im->c, im->line, (int)left, &e)) {
			if (e->code == MAIL_ERR_TIMEOUT) {
				g_error_free(e);
				break;
			}
			g_propagate_error(err, e);
			return FALSE;
		}
		log_line("S:", im->line->str);
		const char *l = im->line->str;
		if (!strncmp(l, "* ", 2) && (strstr(l, " EXISTS") || strstr(l, " EXPUNGE") || strstr(l, " FETCH") ||
					     strstr(l, "VANISHED") || strstr(l, " RECENT"))) {
			if (strstr(l, " EXPUNGE") || strstr(l, "VANISHED"))
				im->expunged = TRUE;
			*changed = TRUE;
			/* a FETCH may carry a literal: read past it */
			if (l[im->line->len - 1] == '}') {
				im->pos = 2;
				Node *r = read_rest(im, err);
				if (!r)
					return FALSE;
				node_free(r);
			}
			break;
		}
		if (!g_ascii_strncasecmp(l, "* BYE", 5)) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "%s ended the connection.", im->host);
			return FALSE;
		}
	}
	if (!conn_write(im->c, "DONE\r\n", 6, err))
		return FALSE;
	return finish(im, NULL, NULL, err);
}
