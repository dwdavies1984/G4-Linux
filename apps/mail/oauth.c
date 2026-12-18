/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Signing in with Google and Microsoft: OAuth 2.0 for installed programs (RFC 8252),
 * with PKCE (RFC 7636).
 *
 * The sign-in happens in the default browser, never in a web view inside Mail (Google
 * refuses those, and a page inside Mail could read what you type). Mail listens on
 * 127.0.0.1 at a port the system picks, makes a random verifier and state, and opens
 * the provider's page with the verifier's SHA-256 (the challenge). You sign in there;
 * the provider sends the browser back to that port with a one-time code and the state.
 * Only a request with our state is taken (anything else running on this Mac could
 * knock on the port); the code and the verifier are then exchanged for an access token
 * (an hour's) and a refresh token, over Mail's own TLS (tls.c).
 *
 * The refresh token is kept where passwords are (the login keychain); access tokens
 * stay in memory only, and are made again from the refresh token as they run out. If
 * the provider ends the sign-in (you revoked Mail's access, or the refresh token
 * expired), Mail asks you to sign in again.
 *
 * Who Mail is to the provider (its client ID, and Google's client "secret", which for
 * a desktop program is not secret) comes from oauth.conf, written when G4 Linux is
 * registered with each provider (docs/park/mail-oauth.md). Shipped empty, Google falls
 * back to app passwords and Microsoft waits for an update. Never another program's.
 *
 * Nothing here logs a token, a code or the verifier. */
#include "mail.h"
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <openssl/rand.h>

#ifndef MAIL_OAUTH_CONF
#define MAIL_OAUTH_CONF "/usr/share/g4linux/mail/oauth.conf"
#endif

typedef struct {
	const char *id, *name;
	const char *authorize, *token;   /* (Microsoft's: %s is the tenant) */
	const char *scope;
	const char *redirect_host;       /* the loopback, as the provider wants it written */
	gboolean rotates;                /* a refresh gives a new refresh token */
} Service;

static const Service SERVICES[] = {
	/* Google: a "Desktop app" client; loopback by IP address, as Google asks */
	{"google", "Google", "https://accounts.google.com/o/oauth2/v2/auth", "https://oauth2.googleapis.com/token",
	 "https://mail.google.com/", "127.0.0.1", FALSE},
	/* Microsoft: a public client ("Mobile and desktop applications"), whose portal
	 * takes http://localhost; the port isn't compared */
	{"microsoft", "Microsoft", "https://login.microsoftonline.com/%s/oauth2/v2.0/authorize",
	 "https://login.microsoftonline.com/%s/oauth2/v2.0/token",
	 "https://outlook.office.com/IMAP.AccessAsUser.All https://outlook.office.com/SMTP.Send offline_access", "localhost", TRUE},
};

static const Service *service(const char *id)
{
	for (gsize i = 0; id && i < G_N_ELEMENTS(SERVICES); i++)
		if (!strcmp(SERVICES[i].id, id))
			return &SERVICES[i];
	return NULL;
}

const char *oauth_service_for_provider(const Provider *p)
{
	if (!p)
		return NULL;
	if (!strcmp(p->id, "gmail"))
		return "google";
	if (!strcmp(p->id, "outlook"))
		return "microsoft";
	return NULL;
}

const char *oauth_service_for(const Account *a)
{
	return oauth_service_for_provider(provider_for_account(a));
}

const char *oauth_name(const char *id)
{
	const Service *s = service(id);
	return s ? s->name : id;
}

/* ---- oauth.conf: [google] ClientID, ClientSecret; [microsoft] ClientID, Tenant ---- */

static GKeyFile *conf(void)
{
	static GKeyFile *k;
	static gsize once;
	if (g_once_init_enter(&once)) {
		k = g_key_file_new();
		const char *path = g_getenv("G4_MAIL_OAUTH_CONF");
		g_key_file_load_from_file(k, path && *path ? path : MAIL_OAUTH_CONF, G_KEY_FILE_NONE, NULL);
		g_once_init_leave(&once, 1);
	}
	return k;
}

static char *conf_str(const char *svc, const char *key)
{
	char *v = g_key_file_get_string(conf(), svc, key, NULL);
	if (v)
		g_strstrip(v);
	if (v && !*v)
		g_clear_pointer(&v, g_free);
	return v;
}

gboolean oauth_configured(const char *svc)
{
	if (!service(svc))
		return FALSE;
	char *id = conf_str(svc, "ClientID");
	gboolean ok = id != NULL;
	g_free(id);
	return ok;
}

/* the endpoint: the conf's (a test server's) or the provider's */
static char *endpoint(const Service *s, const char *key, const char *def)
{
	char *v = conf_str(s->id, key);
	if (v)
		return v;
	char *tenant = conf_str(s->id, "Tenant");
	char *r = strstr(def, "%s") ? g_strdup_printf(def, tenant ? tenant : "common") : g_strdup(def);
	g_free(tenant);
	return r;
}

/* ---- Small pieces: base64url, PKCE, form encoding, JSON ---- */

static char *b64url(const guchar *d, gsize n)
{
	char *b = g_base64_encode(d, n);
	for (char *p = b; *p; p++)
		*p = *p == '+' ? '-' : *p == '/' ? '_' : *p;
	char *eq = strchr(b, '=');
	if (eq)
		*eq = 0;
	return b;
}

/* NULL only if the system has no randomness to give (then there's no safe sign-in) */
static char *random_b64url(int nbytes)
{
	guchar b[64];
	if (nbytes > (int)sizeof b || RAND_bytes(b, nbytes) != 1)
		return NULL;
	char *r = b64url(b, nbytes);
	memset(b, 0, sizeof b);
	return r;
}

char *oauth_pkce_challenge(const char *verifier)
{
	guint8 d[32];
	gsize n = sizeof d;
	GChecksum *c = g_checksum_new(G_CHECKSUM_SHA256);
	g_checksum_update(c, (const guchar *)verifier, strlen(verifier));
	g_checksum_get_digest(c, d, &n);
	g_checksum_free(c);
	return b64url(d, n);
}

static void form_add(GString *f, const char *k, const char *v)
{
	if (!v)
		return;
	char *e = g_uri_escape_string(v, NULL, FALSE);
	g_string_append_printf(f, "%s%s=%s", f->len ? "&" : "", k, e);
	memset(e, 0, strlen(e));
	g_free(e);
}

/* JSON: just enough for a token endpoint's answer, a flat object of strings and
 * numbers (anything nested is skipped). The value as text, or NULL. */
static const char *json_ws(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	return p;
}

/* a string at p (just after its "), unescaped into out (may be NULL); returns the end */
static const char *json_string(const char *p, GString *out)
{
	while (*p && *p != '"') {
		if (*p != '\\') {
			if (out)
				g_string_append_c(out, *p);
			p++;
			continue;
		}
		p++;
		char c = *p ? *p++ : 0;
		gunichar u = 0;
		switch (c) {
		case 'b': u = '\b'; break;
		case 'f': u = '\f'; break;
		case 'n': u = '\n'; break;
		case 'r': u = '\r'; break;
		case 't': u = '\t'; break;
		case 'u': {
			for (int i = 0; i < 4 && g_ascii_isxdigit(*p); i++, p++)
				u = u * 16 + g_ascii_xdigit_value(*p);
			if (u >= 0xD800 && u < 0xDC00 && p[0] == '\\' && p[1] == 'u') {
				gunichar lo = 0;
				const char *q = p + 2;
				for (int i = 0; i < 4 && g_ascii_isxdigit(*q); i++, q++)
					lo = lo * 16 + g_ascii_xdigit_value(*q);
				if (lo >= 0xDC00 && lo < 0xE000) {
					u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
					p = q;
				}
			}
			break;
		}
		case 0: return p;
		default: u = (guchar)c;
		}
		if (out && u && g_unichar_validate(u))
			g_string_append_unichar(out, u);
	}
	return *p ? p + 1 : p;
}

/* past one value of any kind */
static const char *json_skip(const char *p, int depth)
{
	p = json_ws(p);
	if (depth > 32 || !*p)
		return p;
	if (*p == '"')
		return json_string(p + 1, NULL);
	if (*p == '{' || *p == '[') {
		char close = *p == '{' ? '}' : ']';
		p = json_ws(p + 1);
		while (*p && *p != close) {
			p = json_skip(p, depth + 1);
			p = json_ws(p);
			if (*p == ':' || *p == ',')
				p++;
			p = json_ws(p);
		}
		return *p ? p + 1 : p;
	}
	while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t')
		p++;
	return p;
}

char *oauth_json_get(const char *json, const char *key)
{
	const char *p = json ? json_ws(json) : "";
	if (*p != '{')
		return NULL;
	p = json_ws(p + 1);
	while (*p == '"') {
		GString *k = g_string_new(NULL);
		p = json_ws(json_string(p + 1, k));
		gboolean want = !strcmp(k->str, key);
		g_string_free(k, TRUE);
		if (*p != ':')
			return NULL;
		p = json_ws(p + 1);
		if (want) {
			if (*p == '"') {
				GString *v = g_string_new(NULL);
				json_string(p + 1, v);
				return g_string_free(v, FALSE);
			}
			if (*p == '{' || *p == '[')
				return NULL;
			const char *e = json_skip(p, 0);
			return e > p ? g_strndup(p, e - p) : NULL;
		}
		p = json_ws(json_skip(p, 0));
		if (*p == ',')
			p = json_ws(p + 1);
	}
	return NULL;
}

/* ---- HTTPS POST, over tls.c ---- */

static gboolean parse_https(const char *url, char **host, int *port, char **path)
{
	if (!g_str_has_prefix(url, "https://"))
		return FALSE;
	const char *h = url + 8;
	const char *slash = strchr(h, '/');
	char *hp = slash ? g_strndup(h, slash - h) : g_strdup(h);
	char *colon = strrchr(hp, ':');
	*port = 443;
	if (colon && !strchr(colon, ']')) {
		*port = atoi(colon + 1);
		*colon = 0;
	}
	*host = hp;
	*path = g_strdup(slash ? slash : "/");
	return **host && *port > 0 && *port < 65536;
}

/* POST a form; the answer's body (any status) and its status, or NULL and err. */
static char *https_post(const char *url, const char *form, int *status, GError **err)
{
	char *host = NULL, *path = NULL;
	int port;
	if (!parse_https(url, &host, &port, &path)) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "The sign-in address “%s” isn’t an https:// one.", url);
		g_free(host);
		g_free(path);
		return NULL;
	}
	char *body = NULL;
	Conn *c = conn_open(host, port, TRUE, 30, err);
	if (!c)
		goto out;
	dbg("POST https://%s:%d%s", host, port, path);
	GString *rq = g_string_new(NULL);
	g_string_append_printf(rq, "POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: G4LinuxMail/1\r\nAccept: application/json\r\n"
			       "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %" G_GSIZE_FORMAT "\r\n"
			       "Connection: close\r\n\r\n%s", path, host, strlen(form), form);
	gboolean ok = conn_write(c, rq->str, rq->len, err);
	memset(rq->str, 0, rq->len);
	g_string_free(rq, TRUE);
	GString *line = g_string_new(NULL);
	if (ok)
		ok = conn_read_line(c, line, 30000, err);
	if (ok && (!g_str_has_prefix(line->str, "HTTP/1.") || line->len < 12)) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s answered in a way Mail can’t read.", host);
		ok = FALSE;
	}
	*status = ok ? atoi(line->str + 9) : 0;
	gint64 length = -1;
	gboolean chunked = FALSE;
	while (ok) {
		if (!conn_read_line(c, line, 30000, err)) {
			ok = FALSE;
			break;
		}
		if (!line->len)
			break;
		if (!g_ascii_strncasecmp(line->str, "Content-Length:", 15))
			length = g_ascii_strtoll(line->str + 15, NULL, 10);
		else if (!g_ascii_strncasecmp(line->str, "Transfer-Encoding:", 18) && strstr(line->str, "chunked"))
			chunked = TRUE;
	}
	GString *b = g_string_new(NULL);
	if (ok && chunked) {
		for (;;) {
			if (!conn_read_line(c, line, 30000, err)) {
				ok = FALSE;
				break;
			}
			gint64 n = g_ascii_strtoll(line->str, NULL, 16);
			if (n <= 0)
				break;
			if (b->len + n > 256 * 1024 || !conn_read_bytes(c, b, n, err) || !conn_read_line(c, line, 30000, err)) {
				ok = FALSE;
				break;
			}
		}
	} else if (ok && length >= 0) {
		ok = length <= 256 * 1024 && conn_read_bytes(c, b, length, err);
	} else if (ok) {
		/* to the end of the connection */
		GError *e = NULL;
		while (b->len < 256 * 1024 && conn_read_line(c, line, 30000, &e))
			g_string_append_printf(b, "%s\n", line->str);
		g_clear_error(&e);
	}
	if (ok && !*err)
		body = g_string_free(b, FALSE);
	else
		g_string_free(b, TRUE);
	if (!ok && err && !*err)
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s’s answer was too long.", host);
	dbg("POST: HTTP %d", *status);
	g_string_free(line, TRUE);
	conn_close(c);
out:
	g_free(host);
	g_free(path);
	return body;
}

typedef struct {
	char *access, *refresh;
	int expires_in;
} Tokens;

static void tokens_clear(Tokens *t)
{
	wipe_free(t->access);
	wipe_free(t->refresh);
	t->access = t->refresh = NULL;
}

/* The token endpoint: a grant (a code, or a refresh token) for tokens. */
static gboolean token_request(const Service *s, GString *form, Tokens *t, GError **err)
{
	char *cid = conf_str(s->id, "ClientID"), *secret = conf_str(s->id, "ClientSecret");
	form_add(form, "client_id", cid);
	form_add(form, "client_secret", secret);   /* (Google's desktop clients have one; it isn't secret) */
	char *url = endpoint(s, "TokenURL", s->token);
	int status = 0;
	char *body = https_post(url, form->str, &status, err);
	memset(form->str, 0, form->len);
	g_free(url);
	g_free(cid);
	wipe_free(secret);
	if (!body)
		return FALSE;
	gboolean ok = FALSE;
	char *access = oauth_json_get(body, "access_token");
	if (status == 200 && access && *access) {
		t->access = access;
		access = NULL;
		t->refresh = oauth_json_get(body, "refresh_token");
		char *ex = oauth_json_get(body, "expires_in");
		t->expires_in = ex ? atoi(ex) : 3600;
		g_free(ex);
		ok = TRUE;
	} else {
		char *e = oauth_json_get(body, "error"), *d = oauth_json_get(body, "error_description");
		/* invalid_grant: the refresh token was revoked or ran out, or the code was used */
		int code = status >= 500 ? MAIL_ERR_NET : e && !strcmp(e, "invalid_grant") ? MAIL_ERR_SIGNIN : MAIL_ERR_PROTO;
		/* (Microsoft's descriptions run to several lines of trace ids: the first is enough) */
		if (d && strchr(d, '\n'))
			*strchr(d, '\n') = 0;
		if (d && strstr(d, " Trace ID:"))
			*strstr(d, " Trace ID:") = 0;
		GString *m = g_string_new(NULL);
		g_string_append_printf(m, "%s said: %s", s->name, e ? e : status ? "an error" : "nothing Mail could read");
		if (d && *d)
			g_string_append_printf(m, " (%s)", g_strstrip(d));
		g_set_error_literal(err, MAIL_ERROR, code, m->str);
		g_string_free(m, TRUE);
		dbg("token endpoint: HTTP %d, %s", status, e ? e : "?");
		g_free(e);
		g_free(d);
	}
	wipe_free(access);
	wipe_free(body);
	return ok;
}

/* ---- The sign-in ---- */

struct OAuthFlow {
	const Service *s;
	char *verifier, *state, *redirect, *url;
	int fd[2];               /* 127.0.0.1, and ::1 for "localhost" when there is one */
	int cancel[2];
	GThread *thread;
	GMainContext *ctx;
	OAuthDone done;
	gpointer user;
	gboolean cancelled;      /* (main context only) */
	/* the thread's answer */
	Tokens t;
	GError *err;
};

static void flow_free(OAuthFlow *f)
{
	wipe_free(f->verifier);
	g_free(f->state);
	g_free(f->redirect);
	g_free(f->url);
	for (int i = 0; i < 2; i++) {
		if (f->fd[i] >= 0)
			close(f->fd[i]);
		if (f->cancel[i] >= 0)
			close(f->cancel[i]);
	}
	tokens_clear(&f->t);
	g_clear_error(&f->err);
	if (f->ctx)
		g_main_context_unref(f->ctx);
	g_free(f);
}

/* the page the browser shows when it comes back: plain, no pictures or scripts */
static void reply_page(int fd, int status, const char *title, const char *text)
{
	char *esc_t = g_markup_escape_text(title, -1), *esc_x = g_markup_escape_text(text, -1);
	char *html = g_strdup_printf(
		"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Mail</title><style>"
		"body{font-family:Inter,sans-serif;background:#ececec;color:#1d1d1f;margin:0;display:flex;align-items:center;"
		"justify-content:center;height:100vh}div{background:#fff;border-radius:10px;padding:28px 36px;max-width:420px;"
		"box-shadow:0 1px 4px rgba(0,0,0,.15)}h1{font-size:17px;margin:0 0 8px}p{font-size:13px;margin:0;color:#555}"
		"@media(prefers-color-scheme:dark){body{background:#1e1e1e;color:#eee}div{background:#2b2b2b}p{color:#aaa}}"
		"</style></head><body><div><h1>%s</h1><p>%s</p></div></body></html>", esc_t, esc_x);
	char *head = g_strdup_printf("HTTP/1.1 %d %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %" G_GSIZE_FORMAT
				     "\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n\r\n",
				     status, status == 200 ? "OK" : status == 404 ? "Not Found" : "Bad Request", strlen(html));
	if (write(fd, head, strlen(head)) < 0 || write(fd, html, strlen(html)) < 0)
		dbg("sign-in: the browser went away before the page");
	g_free(head);
	g_free(html);
	g_free(esc_t);
	g_free(esc_x);
}

/* The request's query, from "GET /?a=b&c=d HTTP/1.1": NULL if it isn't one for "/" */
static GHashTable *read_query(const char *req)
{
	if (strncmp(req, "GET /", 5))
		return NULL;
	const char *p = req + 4;
	const char *end = strchr(p, ' ');
	if (!end)
		return NULL;
	char *target = g_strndup(p, end - p);
	char *q = strchr(target, '?');
	if (q)
		*q++ = 0;
	GHashTable *t = NULL;
	if (!strcmp(target, "/")) {
		t = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)wipe_free);
		gchar **kv = g_strsplit(q ? q : "", "&", -1);
		for (int i = 0; kv[i]; i++) {
			char *eq = strchr(kv[i], '=');
			if (!eq)
				continue;
			*eq = 0;
			for (char *c = eq + 1; *c; c++)
				if (*c == '+')
					*c = ' ';
			char *k = g_uri_unescape_string(kv[i], NULL), *v = g_uri_unescape_string(eq + 1, NULL);
			if (k && v)
				g_hash_table_replace(t, k, v);
			else
				g_free(k), g_free(v);
		}
		for (int i = 0; kv[i]; i++)
			memset(kv[i], 0, strlen(kv[i]));
		g_strfreev(kv);
	}
	memset(target, 0, strlen(target));
	g_free(target);
	return t;
}

/* One connection to the port: TRUE once the sign-in is over (well or not). */
static gboolean handle(OAuthFlow *f, int c)
{
	/* the request's head, within 10 seconds and 16 KB */
	GString *rq = g_string_new(NULL);
	gint64 end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	while (!strstr(rq->str, "\r\n\r\n") && rq->len < 16384) {
		int left = (int)((end - g_get_monotonic_time()) / 1000);
		struct pollfd p[2] = {{c, POLLIN, 0}, {f->cancel[0], POLLIN, 0}};
		if (left <= 0 || poll(p, 2, left) <= 0 || p[1].revents)
			break;
		char buf[2048];
		ssize_t n = read(c, buf, sizeof buf);
		if (n <= 0)
			break;
		g_string_append_len(rq, buf, n);
	}
	GHashTable *q = strstr(rq->str, "\r\n\r\n") ? read_query(rq->str) : NULL;
	memset(rq->str, 0, rq->len);
	g_string_free(rq, TRUE);
	if (!q) {
		/* (a browser's /favicon.ico, or anything else) */
		reply_page(c, 404, "Not here", "This is Mail’s sign-in, waiting for your provider.");
		return FALSE;
	}
	const char *state = g_hash_table_lookup(q, "state");
	const char *code = g_hash_table_lookup(q, "code");
	const char *error = g_hash_table_lookup(q, "error");
	if (!state || strcmp(state, f->state)) {
		/* not the sign-in Mail started: ignored, and Mail keeps waiting for its own */
		dbg("sign-in: a request without our state, ignored");
		reply_page(c, 400, "This isn’t Mail’s sign-in", "Mail didn’t start this sign-in, so it ignored it.");
		g_hash_table_unref(q);
		return FALSE;
	}
	gboolean over = TRUE;
	if (error) {
		const char *d = g_hash_table_lookup(q, "error_description");
		gboolean denied = !strcmp(error, "access_denied");
		g_set_error(&f->err, MAIL_ERROR, MAIL_ERR_SIGNIN, denied ? "You didn’t allow Mail to use your %s account."
									  : "%s couldn’t sign you in: %s", f->s->name, d ? d : error);
		reply_page(c, 200, "Mail isn’t signed in", denied ? "You didn’t allow Mail access. You can close this tab."
								  : "The sign-in didn’t finish. You can close this tab and try again in Mail.");
	} else if (code && *code) {
		GString *form = g_string_new(NULL);
		form_add(form, "grant_type", "authorization_code");
		form_add(form, "code", code);
		form_add(form, "redirect_uri", f->redirect);
		form_add(form, "code_verifier", f->verifier);
		if (f->s->rotates)
			form_add(form, "scope", f->s->scope);
		gboolean ok = token_request(f->s, form, &f->t, &f->err);
		g_string_free(form, TRUE);
		if (ok && (!f->t.refresh || !*f->t.refresh)) {
			/* (without one Mail would have to ask again within the hour) */
			tokens_clear(&f->t);
			g_set_error(&f->err, MAIL_ERROR, MAIL_ERR_SIGNIN, "%s signed you in, but didn’t let Mail stay signed in.",
				    f->s->name);
			ok = FALSE;
		}
		if (ok)
			reply_page(c, 200, "Mail is signed in", "You can close this tab and go back to Mail.");
		else
			reply_page(c, 200, "Mail isn’t signed in", f->err ? f->err->message : "Something went wrong.");
	} else {
		reply_page(c, 400, "Mail isn’t signed in", "The provider sent the browser back without a code.");
		over = FALSE;
	}
	g_hash_table_unref(q);
	return over;
}

static gboolean deliver(gpointer p)
{
	OAuthFlow *f = p;
	g_thread_join(f->thread);
	f->thread = NULL;
	if (!f->cancelled && f->done)
		f->done(f->t.refresh, f->t.access, f->t.expires_in, f->err, f->user);
	flow_free(f);
	return G_SOURCE_REMOVE;
}

static gpointer flow_thread(gpointer p)
{
	OAuthFlow *f = p;
	gint64 end = g_get_monotonic_time() + 15 * 60 * G_USEC_PER_SEC;
	gboolean over = FALSE;
	while (!over) {
		int left = (int)((end - g_get_monotonic_time()) / 1000);
		if (left <= 0) {
			g_set_error(&f->err, MAIL_ERROR, MAIL_ERR_TIMEOUT, "The sign-in wasn’t finished within 15 minutes.");
			break;
		}
		struct pollfd pf[3] = {{f->cancel[0], POLLIN, 0}, {f->fd[0], POLLIN, 0}, {f->fd[1], POLLIN, 0}};
		int n = poll(pf, f->fd[1] >= 0 ? 3 : 2, left);
		if (n < 0 && errno != EINTR)
			break;
		if (pf[0].revents) {
			g_set_error(&f->err, MAIL_ERROR, MAIL_ERR_CANCELLED, "Cancelled.");
			break;
		}
		for (int i = 1; i < 3 && !over; i++) {
			if (!(pf[i].revents & POLLIN))
				continue;
			int c = accept4(f->fd[i - 1], NULL, NULL, SOCK_CLOEXEC);
			if (c < 0)
				continue;
			over = handle(f, c);
			close(c);
		}
	}
	/* the port closes now, before anything else */
	for (int i = 0; i < 2; i++)
		if (f->fd[i] >= 0)
			close(f->fd[i]), f->fd[i] = -1;
	/* (always queued: invoked, it could run here, on this thread, which it joins) */
	GSource *src = g_idle_source_new();
	g_source_set_callback(src, deliver, f, NULL);
	g_source_attach(src, f->ctx);
	g_source_unref(src);
	return NULL;
}

static int listen_on(int family, int port, int *got)
{
	int fd = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	int r;
	if (family == AF_INET) {
		struct sockaddr_in a = {0};
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		r = bind(fd, (struct sockaddr *)&a, sizeof a);
	} else {
		struct sockaddr_in6 a = {0};
		a.sin6_family = AF_INET6;
		a.sin6_port = htons(port);
		a.sin6_addr = in6addr_loopback;
		int one = 1;
		setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
		r = bind(fd, (struct sockaddr *)&a, sizeof a);
	}
	if (r < 0 || listen(fd, 8) < 0) {
		close(fd);
		return -1;
	}
	if (got) {
		struct sockaddr_in a;
		socklen_t l = sizeof a;
		getsockname(fd, (struct sockaddr *)&a, &l);
		*got = ntohs(a.sin_port);
	}
	return fd;
}

OAuthFlow *oauth_signin(const char *svc, const char *login_hint, OAuthDone done, gpointer user, GError **err)
{
	const Service *s = service(svc);
	char *cid = s ? conf_str(s->id, "ClientID") : NULL;
	if (!cid) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "Mail can’t sign in to %s yet.", s ? s->name : svc);
		return NULL;
	}
	OAuthFlow *f = g_new0(OAuthFlow, 1);
	f->s = s;
	f->fd[0] = f->fd[1] = f->cancel[0] = f->cancel[1] = -1;
	f->done = done;
	f->user = user;
	/* 127.0.0.1 at a port the system picks (never on the network); for "localhost",
	 * ::1 at the same port too, as the browser may try that first */
	int port = 0;
	f->fd[0] = listen_on(AF_INET, 0, &port);
	if (f->fd[0] >= 0 && !strcmp(s->redirect_host, "localhost"))
		f->fd[1] = listen_on(AF_INET6, port, NULL);
	if (f->fd[0] < 0 || pipe2(f->cancel, O_CLOEXEC | O_NONBLOCK) < 0) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "Mail couldn’t wait for the sign-in: %s", g_strerror(errno));
		g_free(cid);
		flow_free(f);
		return NULL;
	}
	f->verifier = random_b64url(32);   /* 43 characters, as RFC 7636 asks */
	f->state = random_b64url(16);
	if (!f->verifier || !f->state) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "Mail couldn’t make the sign-in’s random numbers.");
		g_free(cid);
		flow_free(f);
		return NULL;
	}
	f->redirect = g_strdup_printf("http://%s:%d", s->redirect_host, port);
	char *challenge = oauth_pkce_challenge(f->verifier);
	char *auth = endpoint(s, "AuthorizeURL", s->authorize);
	GString *q = g_string_new(NULL);
	form_add(q, "client_id", cid);
	form_add(q, "response_type", "code");
	form_add(q, "redirect_uri", f->redirect);
	form_add(q, "scope", s->scope);
	form_add(q, "state", f->state);
	form_add(q, "code_challenge", challenge);
	form_add(q, "code_challenge_method", "S256");
	form_add(q, "login_hint", login_hint && *login_hint ? login_hint : NULL);
	if (!strcmp(s->id, "google")) {
		/* a refresh token, every time (Google gives one only at the first consent otherwise) */
		form_add(q, "access_type", "offline");
		form_add(q, "prompt", "consent");
	} else {
		form_add(q, "response_mode", "query");
	}
	f->url = g_strdup_printf("%s%s%s", auth, strchr(auth, '?') ? "&" : "?", q->str);
	g_string_free(q, TRUE);
	g_free(auth);
	g_free(challenge);
	g_free(cid);
	dbg("sign-in with %s: waiting on %s", s->name, f->redirect);
	if (!oauth_flow_reopen(f, err)) {
		flow_free(f);
		return NULL;
	}
	f->ctx = g_main_context_ref_thread_default();
	f->thread = g_thread_new("mail-signin", flow_thread, f);
	return f;
}

const char *oauth_flow_url(OAuthFlow *f)
{
	return f->url;
}

gboolean oauth_flow_reopen(OAuthFlow *f, GError **err)
{
	GError *e = NULL;
	if (g_app_info_launch_default_for_uri(f->url, NULL, &e))
		return TRUE;
	g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "Mail couldn’t open %s’s sign-in page in your browser: %s", f->s->name,
		    e->message);
	g_error_free(e);
	return FALSE;
}

void oauth_flow_cancel(OAuthFlow *f)
{
	if (!f)
		return;
	f->cancelled = TRUE;
	f->done = NULL;
	if (write(f->cancel[1], "x", 1) < 0)
		dbg("sign-in: cancel: %s", g_strerror(errno));
}

/* ---- Access tokens, in memory ---- */

typedef struct {
	char *token;
	gint64 until;            /* real time, µs */
} Cached;

static GMutex cache_lock, refresh_lock;
static GHashTable *cache;    /* account id -> Cached* */

static void cached_free(Cached *c)
{
	wipe_free(c->token);
	g_free(c);
}

void oauth_remember(const char *id, const char *token, int expires_in)
{
	g_mutex_lock(&cache_lock);
	if (!cache)
		cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)cached_free);
	Cached *c = g_new0(Cached, 1);
	c->token = g_strdup(token);
	c->until = g_get_real_time() + (gint64)(expires_in > 0 ? expires_in : 3600) * G_USEC_PER_SEC;
	g_hash_table_replace(cache, g_strdup(id), c);
	g_mutex_unlock(&cache_lock);
}

void oauth_forget(const char *id)
{
	g_mutex_lock(&cache_lock);
	if (cache)
		g_hash_table_remove(cache, id);
	g_mutex_unlock(&cache_lock);
}

/* a kept token with more than two minutes left */
static char *cached_token(const char *id)
{
	g_mutex_lock(&cache_lock);
	Cached *c = cache ? g_hash_table_lookup(cache, id) : NULL;
	char *r = c && c->until - 120 * G_USEC_PER_SEC > g_get_real_time() ? g_strdup(c->token) : NULL;
	g_mutex_unlock(&cache_lock);
	return r;
}

char *oauth_access_token(Account *a, gboolean force, gboolean *fresh, GError **err)
{
	if (fresh)
		*fresh = FALSE;
	const char *svc = oauth_service_for(a);
	const Service *s = service(svc);
	if (!s) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "Mail doesn’t know how to sign in to this account’s provider.");
		return NULL;
	}
	char *tok = force ? NULL : cached_token(a->id);
	if (tok)
		return tok;
	/* one refresh at a time (the workers and a sending thread may all want one) */
	g_mutex_lock(&refresh_lock);
	tok = force ? NULL : cached_token(a->id);
	if (tok) {
		g_mutex_unlock(&refresh_lock);
		return tok;
	}
	if (!oauth_configured(s->id)) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_SIGNIN, "Mail can’t sign in to %s in this version of G4 Linux.", s->name);
		g_mutex_unlock(&refresh_lock);
		return NULL;
	}
	char *refresh = secret_lookup(a->id);
	if (!refresh || !*refresh) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_SIGNIN, "Mail isn’t signed in to %s for %s.", s->name, a->email);
		wipe_free(refresh);
		g_mutex_unlock(&refresh_lock);
		return NULL;
	}
	GString *form = g_string_new(NULL);
	form_add(form, "grant_type", "refresh_token");
	form_add(form, "refresh_token", refresh);
	if (s->rotates)
		form_add(form, "scope", s->scope);
	Tokens t = {0};
	gboolean ok = token_request(s, form, &t, err);
	g_string_free(form, TRUE);
	if (ok) {
		oauth_remember(a->id, t.access, t.expires_in);
		if (t.refresh && *t.refresh && strcmp(t.refresh, refresh)) {
			/* Microsoft hands out a new refresh token with each: keep the newest */
			char *label = g_strdup_printf("Mail sign-in (%s)", s->name);
			GError *e = NULL;
			if (!secret_store_labelled(a->id, t.refresh, label, &e)) {
				dbg("sign-in: the new refresh token couldn’t be kept: %s", e ? e->message : "?");
				g_clear_error(&e);
			}
			g_free(label);
		}
		tok = g_strdup(t.access);
		if (fresh)
			*fresh = TRUE;
		dbg("sign-in with %s: a new access token for %s (%d s)", s->name, a->id, t.expires_in);
	} else {
		oauth_forget(a->id);
		if (err && *err && (*err)->code == MAIL_ERR_SIGNIN)
			g_prefix_error(err, "%s ended Mail’s sign-in for %s. ", s->name, a->email);
	}
	tokens_clear(&t);
	wipe_free(refresh);
	g_mutex_unlock(&refresh_lock);
	return tok;
}
