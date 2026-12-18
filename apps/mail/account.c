/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Accounts: their settings (~/.config/g4linux/mail/accounts.conf, no passwords in
 * it), the providers Mail knows, finding the settings for any other address, and
 * keeping passwords.
 *
 * Finding settings, in order: the providers built in; the domain's own autoconfig
 * file (https://autoconfig.DOMAIN/mail/config-v1.1.xml, then its .well-known);
 * Mozilla's ISPDB (which learns only the domain, never the address); the domain's
 * MX record (an address at your own domain hosted by Google, Microsoft, Fastmail...);
 * and last, a guess (imap.DOMAIN, mail.DOMAIN) that must answer with a good
 * certificate. Only HTTPS is used: settings fetched in the clear could send your
 * password to someone else's server.
 *
 * Signing in with Google or Microsoft (oauth.c): the account says Authentication=oauth2,
 * and what's kept where its password would be is the refresh token.
 *
 * Passwords: in the login keychain (g4linux/keychain) when its service runs in this
 * session; else in the Secret Service (a keyring) when Mail is built with libsecret
 * and one is running; otherwise in ~/.local/share/g4linux/mail/passwords, a file
 * only you can read (mode 600, in a folder only you can open). That file isn't
 * encrypted: anything running as you could read it, as it could read your mail. */
#include "mail.h"
#include <curl/curl.h>
#include <glib/gstdio.h>
#ifdef HAVE_LIBSECRET
#include <libsecret/secret.h>
#endif
#ifdef HAVE_KEYCHAIN
#include "kc-client.h"
#endif

GPtrArray *accounts;

/* Where each provider that takes only app passwords has you make one, in its own
 * words for the buttons (their help pages, December 2026). */
static const AppPassword AP_GOOGLE = {
	"Google needs an app password for Mail.", "Google",
	{"Turn on 2-Step Verification for your Google Account, if it isn’t on already.",
	 "Click Open Google’s App Passwords Page, sign in, and make an app password named “G4 Linux Mail”.",
	 "Copy the 16-character password Google shows you and paste it below."},
	"Open Google’s App Passwords Page", "https://myaccount.google.com/apppasswords", 16,
};
static const AppPassword AP_YAHOO = {
	"Yahoo needs an app password for Mail.", "Yahoo",
	{"Click Open Yahoo’s Account Security Page and sign in.",
	 "Under External connections, click Create app password, name it “G4 Linux Mail” and click Generate password.",
	 "Copy the password Yahoo shows you and paste it below."},
	"Open Yahoo’s Account Security Page", "https://login.yahoo.com/account/security", 0,
};
static const AppPassword AP_ICLOUD = {
	"iCloud needs an app-specific password for Mail.", "iCloud",
	{"Click Open the iCloud Account Page and sign in (two-factor authentication must be on).",
	 "Under Sign-In and Security, choose App-Specific Passwords and make one named “G4 Linux Mail”.",
	 "Copy the password it shows you and paste it below."},
	"Open the iCloud Account Page", "https://account.apple.com", 0,
};
static const AppPassword AP_FASTMAIL = {
	"Fastmail needs an app password for Mail.", "Fastmail",
	{"Click Open Fastmail’s Security Settings and sign in.",
	 "Under Connected apps & API tokens, click Manage app passwords and access, then New app password, and Generate password.",
	 "Copy the 16-character password Fastmail shows you and paste it below."},
	"Open Fastmail’s Security Settings", "https://app.fastmail.com/settings/security", 16,
};

const Provider providers[] = {
	{"icloud", "iCloud", "icloud.com me.com mac.com", "imap.mail.me.com", "smtp.mail.me.com", 993, 587, SEC_TLS, SEC_STARTTLS, FALSE,
	 "iCloud needs an app-specific password: make one at appleid.apple.com, under Sign-In and Security.", FALSE, &AP_ICLOUD},
	{"gmail", "Google", "gmail.com googlemail.com", "imap.gmail.com", "smtp.gmail.com", 993, 465, SEC_TLS, SEC_TLS, TRUE,
	 "Google needs an app password: turn on 2-Step Verification, then make one at myaccount.google.com/apppasswords.", FALSE,
	 &AP_GOOGLE},
	{"yahoo", "Yahoo!", "yahoo.com yahoo.co.nz yahoo.com.au yahoo.co.uk ymail.com rocketmail.com", "imap.mail.yahoo.com",
	 "smtp.mail.yahoo.com", 993, 465, SEC_TLS, SEC_TLS, FALSE,
	 "Yahoo needs an app password: Account Security, Create app password.", FALSE, &AP_YAHOO},
	{"outlook", "Outlook.com", "outlook.com hotmail.com live.com msn.com passport.com hotmail.co.nz outlook.co.nz live.co.nz",
	 "outlook.office365.com", "smtp-mail.outlook.com", 993, 587, SEC_TLS, SEC_STARTTLS, TRUE,
	 "Since September 2024 Microsoft only lets mail programs sign in to Outlook.com through its own sign-in page. "
	 "A password will be refused.", TRUE, NULL},
	{"fastmail", "Fastmail", "fastmail.com fastmail.fm fastmail.net fastmail.org fastmail.co.uk fastmail.us messagingengine.com",
	 "imap.fastmail.com", "smtp.fastmail.com", 993, 465, SEC_TLS, SEC_TLS, FALSE,
	 "Fastmail needs an app password: Settings, Privacy & Security, Manage app passwords.", FALSE, &AP_FASTMAIL},
	{"xtra", "Spark (Xtra Mail)", "xtra.co.nz", "imap.xtra.co.nz", "send.xtra.co.nz", 993, 465, SEC_TLS, SEC_TLS, FALSE,
	 "Use your Xtra Mail address and password.", FALSE, NULL},
	{"onenz", "One NZ", "vodafone.co.nz vodafone.net.nz clear.net.nz paradise.net.nz ihug.co.nz es.co.nz quik.co.nz wave.co.nz",
	 NULL, NULL, 0, 0, SEC_TLS, SEC_TLS, FALSE,
	 "One NZ (Vodafone) no longer runs its own mail: Mail looks up where your address is kept now.", FALSE, NULL},
	{NULL, NULL, NULL, NULL, NULL, 0, 0, 0, 0, FALSE, NULL, FALSE, NULL},
};

const Provider *provider_by_id(const char *id)
{
	for (const Provider *p = providers; id && p->id; p++)
		if (!strcmp(p->id, id))
			return p;
	return NULL;
}

static char *domain_of(const char *email)
{
	const char *at = email ? strrchr(email, '@') : NULL;
	return at && at[1] ? g_ascii_strdown(at + 1, -1) : NULL;
}

static gboolean in_words(const char *words, const char *w)
{
	gchar **v = g_strsplit(words, " ", -1);
	gboolean r = FALSE;
	for (int i = 0; v[i] && !r; i++)
		r = !g_ascii_strcasecmp(v[i], w);
	g_strfreev(v);
	return r;
}

const Provider *provider_for_email(const char *email)
{
	char *d = domain_of(email);
	const Provider *r = NULL;
	for (const Provider *p = providers; d && p->id && !r; p++)
		if (in_words(p->domains, d))
			r = p;
	g_free(d);
	return r;
}

const Provider *provider_for_account(const Account *a)
{
	const Provider *p = a ? provider_by_id(a->provider) : NULL;
	for (const Provider *q = providers; a && !p && a->imap_host && q->id; q++)
		if (q->imap_host && !g_ascii_strcasecmp(q->imap_host, a->imap_host))
			p = q;
	return p;
}

const AppPassword *app_password_for(const Account *a)
{
	const Provider *p = provider_for_account(a);
	return p ? p->app_password : NULL;
}

char *app_password_clean(const char *typed)
{
	GString *o = g_string_new(NULL);
	for (const char *s = typed ? typed : ""; *s; s = g_utf8_next_char(s)) {
		gunichar c = g_utf8_get_char(s);
		if (!g_unichar_isspace(c) && c != 0xA0 && c != 0x202F && c != 0x2007 && c != 0x200B)
			g_string_append_unichar(o, c);
	}
	return g_string_free(o, FALSE);
}

/* ---- Settings ---- */

Account *account_new(void)
{
	Account *a = g_new0(Account, 1);
	a->imap_port = 993;
	a->smtp_port = 465;
	a->imap_sec = a->smtp_sec = SEC_TLS;
	a->enabled = TRUE;
	a->provider = g_strdup("other");
	return a;
}

void account_free(Account *a)
{
	if (!a)
		return;
	g_free(a->id);
	g_free(a->desc);
	g_free(a->name);
	g_free(a->email);
	g_free(a->imap_host);
	g_free(a->imap_user);
	g_free(a->smtp_host);
	g_free(a->smtp_user);
	g_free(a->signature);
	g_free(a->provider);
	g_free(a->status);
	g_free(a->tls_summary);
	g_free(a);
}

Account *account_copy(const Account *a)
{
	Account *c = g_new0(Account, 1);
	c->id = g_strdup(a->id);
	c->desc = g_strdup(a->desc);
	c->name = g_strdup(a->name);
	c->email = g_strdup(a->email);
	c->imap_host = g_strdup(a->imap_host);
	c->imap_user = g_strdup(a->imap_user);
	c->imap_port = a->imap_port;
	c->imap_sec = a->imap_sec;
	c->smtp_host = g_strdup(a->smtp_host);
	c->smtp_user = g_strdup(a->smtp_user);
	c->smtp_port = a->smtp_port;
	c->smtp_sec = a->smtp_sec;
	c->signature = g_strdup(a->signature);
	c->provider = g_strdup(a->provider);
	c->oauth = a->oauth;
	c->server_saves_sent = a->server_saves_sent;
	c->enabled = a->enabled;
	return c;
}

Account *account_by_id(const char *id)
{
	for (guint i = 0; id && accounts && i < accounts->len; i++) {
		Account *a = accounts->pdata[i];
		if (a->id && !strcmp(a->id, id))   /* (a new one has no id until it's saved) */
			return a;
	}
	return NULL;
}

static char *conf_path(void)
{
	return g_build_filename(dir_config(), "accounts.conf", NULL);
}

void accounts_load(void)
{
	if (!accounts)
		accounts = g_ptr_array_new();
	GKeyFile *k = g_key_file_new();
	char *path = conf_path();
	g_key_file_load_from_file(k, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	gchar **groups = g_key_file_get_groups(k, NULL);
	for (int i = 0; groups && groups[i]; i++) {
		if (!g_str_has_prefix(groups[i], "Account "))
			continue;
		const char *g = groups[i];
		Account *a = account_new();
		a->id = g_strdup(g + 8);
#define S(field, key) do { g_free(a->field); a->field = g_key_file_get_string(k, g, key, NULL); } while (0)
		S(desc, "Description");
		S(name, "Name");
		S(email, "Email");
		S(imap_host, "IncomingServer");
		S(imap_user, "IncomingUser");
		S(smtp_host, "OutgoingServer");
		S(smtp_user, "OutgoingUser");
		S(signature, "Signature");
		S(provider, "Provider");
#undef S
		if (!a->provider)
			a->provider = g_strdup("other");
		a->imap_port = g_key_file_get_integer(k, g, "IncomingPort", NULL);
		a->smtp_port = g_key_file_get_integer(k, g, "OutgoingPort", NULL);
		char *s = g_key_file_get_string(k, g, "IncomingSecurity", NULL);
		a->imap_sec = s && !g_ascii_strcasecmp(s, "starttls") ? SEC_STARTTLS : SEC_TLS;
		g_free(s);
		s = g_key_file_get_string(k, g, "OutgoingSecurity", NULL);
		a->smtp_sec = s && !g_ascii_strcasecmp(s, "starttls") ? SEC_STARTTLS : SEC_TLS;
		g_free(s);
		if (a->imap_port <= 0)
			a->imap_port = a->imap_sec == SEC_TLS ? 993 : 143;
		if (a->smtp_port <= 0)
			a->smtp_port = a->smtp_sec == SEC_TLS ? 465 : 587;
		a->server_saves_sent = g_key_file_get_boolean(k, g, "ServerSavesSent", NULL);
		s = g_key_file_get_string(k, g, "Authentication", NULL);
		a->oauth = s && !g_ascii_strcasecmp(s, "oauth2");
		g_free(s);
		GError *e = NULL;
		a->enabled = g_key_file_get_boolean(k, g, "Enabled", &e);
		if (e) {
			a->enabled = TRUE;
			g_error_free(e);
		}
		if (!a->email || !a->imap_host || !a->smtp_host) {
			account_free(a);
			continue;
		}
		if (!a->desc || !*a->desc) {
			g_free(a->desc);
			a->desc = g_strdup(a->email);
		}
		g_ptr_array_add(accounts, a);
	}
	g_strfreev(groups);
	g_key_file_free(k);
	g_free(path);
}

void accounts_save(void)
{
	GKeyFile *k = g_key_file_new();
	for (guint i = 0; i < accounts->len; i++) {
		Account *a = accounts->pdata[i];
		if (!a->id) {
			for (int n = 1;; n++) {
				char *id = g_strdup_printf("a%d", n);
				if (!account_by_id(id)) {
					a->id = id;
					break;
				}
				g_free(id);
			}
		}
		char *g = g_strdup_printf("Account %s", a->id);
#define S(key, v) g_key_file_set_string(k, g, key, (v) ? (v) : "")
		S("Description", a->desc);
		S("Name", a->name);
		S("Email", a->email);
		S("IncomingServer", a->imap_host);
		g_key_file_set_integer(k, g, "IncomingPort", a->imap_port);
		S("IncomingSecurity", a->imap_sec == SEC_STARTTLS ? "starttls" : "tls");
		S("IncomingUser", a->imap_user);
		S("OutgoingServer", a->smtp_host);
		g_key_file_set_integer(k, g, "OutgoingPort", a->smtp_port);
		S("OutgoingSecurity", a->smtp_sec == SEC_STARTTLS ? "starttls" : "tls");
		S("OutgoingUser", a->smtp_user);
		S("Signature", a->signature);
		S("Provider", a->provider);
#undef S
		g_key_file_set_boolean(k, g, "ServerSavesSent", a->server_saves_sent);
		if (a->oauth)
			g_key_file_set_string(k, g, "Authentication", "oauth2");
		g_key_file_set_boolean(k, g, "Enabled", a->enabled);
		g_free(g);
	}
	char *path = conf_path();
	gsize n;
	char *data = g_key_file_to_data(k, &n, NULL);
	g_file_set_contents_full(path, data, n, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
	g_free(data);
	g_free(path);
	g_key_file_free(k);
}

void account_remove(Account *a)
{
	sync_stop(a);
	secret_forget(a->id);
	oauth_forget(a->id);
	g_ptr_array_remove(accounts, a);
	accounts_save();
	account_free(a);
}

/* ---- Autoconfig ---- */

typedef struct {
	GString *buf;
} Fetch;

static size_t on_data(char *p, size_t size, size_t n, void *user)
{
	Fetch *f = user;
	if (f->buf->len + size * n > 256 * 1024)
		return 0;
	g_string_append_len(f->buf, p, size * n);
	return size * n;
}

static char *https_get(const char *url, GString *log)
{
	CURL *c = curl_easy_init();
	if (!c)
		return NULL;
	Fetch f = {g_string_new(NULL)};
	curl_easy_setopt(c, CURLOPT_URL, url);
	curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
	curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
	curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(c, CURLOPT_MAXREDIRS, 3L);
	curl_easy_setopt(c, CURLOPT_TIMEOUT, 12L);
	curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
	curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
	curl_easy_setopt(c, CURLOPT_USERAGENT, "G4LinuxMail/1");
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, &f);
	const char *ca = g_getenv("SSL_CERT_FILE");
	if (ca && *ca)
		curl_easy_setopt(c, CURLOPT_CAINFO, ca);
	CURLcode r = curl_easy_perform(c);
	long code = 0;
	curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
	curl_easy_cleanup(c);
	if (log)
		g_string_append_printf(log, "%s: %s\n", url, r != CURLE_OK ? curl_easy_strerror(r) : code == 200 ? "found" : "not there");
	if (r != CURLE_OK || code != 200 || !f.buf->len) {
		g_string_free(f.buf, TRUE);
		return NULL;
	}
	return g_string_free(f.buf, FALSE);
}

typedef struct {
	char *in_host, *in_user, *out_host, *out_user;
	int in_port, out_port;
	Security in_sec, out_sec;
	gboolean in_ok, out_ok, oauth_only;
	/* while parsing */
	int which;            /* 1 imap incoming, 2 smtp outgoing, -1 one we skip */
	char *elem;
	char *host, *user, *sock;
	int port;
	gboolean password;
} Cfg;

static void cfg_start(GMarkupParseContext *ctx, const char *name, const char **an, const char **av, gpointer u, GError **e)
{
	(void)ctx;
	(void)e;
	Cfg *c = u;
	if (!strcmp(name, "incomingServer") || !strcmp(name, "outgoingServer")) {
		const char *type = NULL;
		for (int i = 0; an[i]; i++)
			if (!strcmp(an[i], "type"))
				type = av[i];
		gboolean in = !strcmp(name, "incomingServer");
		c->which = (in && type && !strcmp(type, "imap") && !c->in_ok) ? 1 :
			   (!in && type && !strcmp(type, "smtp") && !c->out_ok) ? 2 : -1;
		g_clear_pointer(&c->host, g_free);
		g_clear_pointer(&c->user, g_free);
		g_clear_pointer(&c->sock, g_free);
		c->port = 0;
		c->password = FALSE;
	}
	g_free(c->elem);
	c->elem = g_strdup(name);
}

static void cfg_text(GMarkupParseContext *ctx, const char *text, gsize len, gpointer u, GError **e)
{
	(void)ctx;
	(void)e;
	Cfg *c = u;
	if (c->which <= 0 || !c->elem)
		return;
	char *t = g_strstrip(g_strndup(text, len));
	if (!strcmp(c->elem, "hostname"))
		g_free(c->host), c->host = g_strdup(t);
	else if (!strcmp(c->elem, "port"))
		c->port = atoi(t);
	else if (!strcmp(c->elem, "socketType"))
		g_free(c->sock), c->sock = g_strdup(t);
	else if (!strcmp(c->elem, "username"))
		g_free(c->user), c->user = g_strdup(t);
	else if (!strcmp(c->elem, "authentication") && (!strcmp(t, "password-cleartext") || !strcmp(t, "plain")))
		c->password = TRUE;
	g_free(t);
}

static void cfg_end(GMarkupParseContext *ctx, const char *name, gpointer u, GError **e)
{
	(void)ctx;
	(void)e;
	Cfg *c = u;
	g_clear_pointer(&c->elem, g_free);
	if ((strcmp(name, "incomingServer") && strcmp(name, "outgoingServer")) || c->which <= 0)
		return;
	/* plain-text servers are skipped: TLS or STARTTLS only */
	gboolean tls = c->sock && !g_ascii_strcasecmp(c->sock, "SSL");
	gboolean starttls = c->sock && !g_ascii_strcasecmp(c->sock, "STARTTLS");
	if (c->host && c->port > 0 && (tls || starttls)) {
		if (!c->password) {
			c->oauth_only = TRUE;
		} else if (c->which == 1) {
			c->in_host = g_strdup(c->host);
			c->in_port = c->port;
			c->in_sec = tls ? SEC_TLS : SEC_STARTTLS;
			c->in_user = g_strdup(c->user);
			c->in_ok = TRUE;
		} else {
			c->out_host = g_strdup(c->host);
			c->out_port = c->port;
			c->out_sec = tls ? SEC_TLS : SEC_STARTTLS;
			c->out_user = g_strdup(c->user);
			c->out_ok = TRUE;
		}
	}
	c->which = 0;
}

static char *fill_in(const char *pattern, const char *email)
{
	if (!pattern)
		return g_strdup(email);
	char *local = g_strndup(email, strcspn(email, "@"));
	char *dom = domain_of(email);
	GString *o = g_string_new(pattern);
	struct { const char *k, *v; } R[] = {{"%EMAILADDRESS%", email}, {"%EMAILLOCALPART%", local}, {"%EMAILDOMAIN%", dom}};
	for (gsize i = 0; i < G_N_ELEMENTS(R); i++) {
		char *p;
		while ((p = strstr(o->str, R[i].k))) {
			gssize at = p - o->str;
			g_string_erase(o, at, strlen(R[i].k));
			g_string_insert(o, at, R[i].v ? R[i].v : "");
		}
	}
	g_free(local);
	g_free(dom);
	return g_string_free(o, FALSE);
}

static gboolean apply_config(Account *a, const char *xml, gboolean *oauth)
{
	Cfg c = {0};
	GMarkupParser p = {cfg_start, cfg_end, cfg_text, NULL, NULL};
	GMarkupParseContext *ctx = g_markup_parse_context_new(&p, 0, &c, NULL);
	g_markup_parse_context_parse(ctx, xml, -1, NULL);
	g_markup_parse_context_free(ctx);
	gboolean ok = c.in_ok && c.out_ok;
	if (ok) {
		g_free(a->imap_host);
		a->imap_host = fill_in(c.in_host, a->email);
		a->imap_port = c.in_port;
		a->imap_sec = c.in_sec;
		g_free(a->imap_user);
		a->imap_user = fill_in(c.in_user, a->email);
		g_free(a->smtp_host);
		a->smtp_host = fill_in(c.out_host, a->email);
		a->smtp_port = c.out_port;
		a->smtp_sec = c.out_sec;
		g_free(a->smtp_user);
		a->smtp_user = fill_in(c.out_user, a->email);
	}
	if (oauth)
		*oauth = !ok && c.oauth_only;
	g_free(c.in_host);
	g_free(c.in_user);
	g_free(c.out_host);
	g_free(c.out_user);
	g_free(c.host);
	g_free(c.user);
	g_free(c.sock);
	g_free(c.elem);
	return ok;
}

static void use_provider(Account *a, const Provider *p)
{
	g_free(a->imap_host);
	g_free(a->smtp_host);
	g_free(a->imap_user);
	g_free(a->smtp_user);
	g_free(a->provider);
	a->imap_host = g_strdup(p->imap_host);
	a->smtp_host = g_strdup(p->smtp_host);
	a->imap_port = p->imap_port;
	a->smtp_port = p->smtp_port;
	a->imap_sec = p->imap_sec;
	a->smtp_sec = p->smtp_sec;
	/* iCloud's IMAP wants the name before the @ (as Mozilla's database says); the rest, the whole address */
	a->imap_user = !strcmp(p->id, "icloud") ? g_strndup(a->email, strcspn(a->email, "@")) : g_strdup(a->email);
	a->smtp_user = g_strdup(a->email);
	a->server_saves_sent = p->saves_sent;
	a->provider = g_strdup(p->id);
	/* For the tests only: G4_MAIL_TEST_PROVIDERS="gmail=localhost:12993:12465,..." puts a
	 * provider's servers on a stand-in (scripts/tests/mail-fake-provider.py), as
	 * G4_MAIL_ISPDB does for the lookups, so that a test never reaches the real ones. */
	const char *t = g_getenv("G4_MAIL_TEST_PROVIDERS");
	gchar **v = t && *t ? g_strsplit(t, ",", -1) : NULL;
	for (int i = 0; v && v[i]; i++) {
		gchar **f = g_strsplit(v[i], ":", -1);
		char *eq = f[0] ? strchr(f[0], '=') : NULL;
		if (eq && g_strv_length(f) == 3 && !strncmp(f[0], p->id, eq - f[0]) && !p->id[eq - f[0]]) {
			g_free(a->imap_host);
			g_free(a->smtp_host);
			a->imap_host = g_strdup(eq + 1);
			a->smtp_host = g_strdup(eq + 1);
			a->imap_port = atoi(f[1]);
			a->smtp_port = atoi(f[2]);
		}
		g_strfreev(f);
	}
	g_strfreev(v);
}

void account_use_provider(Account *a, const Provider *p)
{
	if (p && p->imap_host)
		use_provider(a, p);
}

/* The domain that matters in a host name: "aspmx.l.google.com" -> "google.com",
 * "mx1.xtra.co.nz" -> "xtra.co.nz". */
static char *base_domain(const char *host)
{
	gchar **l = g_strsplit(host, ".", -1);
	int n = g_strv_length(l);
	while (n > 0 && !*l[n - 1])
		n--;
	int keep = 2;
	if (n >= 3 && strlen(l[n - 1]) == 2 &&
	    (!strcmp(l[n - 2], "co") || !strcmp(l[n - 2], "com") || !strcmp(l[n - 2], "net") || !strcmp(l[n - 2], "org") ||
	     !strcmp(l[n - 2], "ac") || !strcmp(l[n - 2], "govt") || !strcmp(l[n - 2], "geek") || !strcmp(l[n - 2], "school")))
		keep = 3;
	GString *o = g_string_new(NULL);
	for (int i = MAX(0, n - keep); i < n; i++)
		g_string_append_printf(o, "%s%s", o->len ? "." : "", l[i]);
	g_strfreev(l);
	return g_string_free(o, FALSE);
}

static char *mx_of(const char *domain)
{
	GResolver *r = g_resolver_get_default();
	GList *recs = g_resolver_lookup_records(r, domain, G_RESOLVER_RECORD_MX, NULL, NULL);
	char *best = NULL;
	guint16 pref = 0xffff;
	for (GList *l = recs; l; l = l->next) {
		guint16 p;
		const char *h;
		g_variant_get(l->data, "(q&s)", &p, &h);
		if (p < pref && h && *h) {
			pref = p;
			g_free(best);
			best = g_strdup(h);
		}
	}
	g_list_free_full(recs, (GDestroyNotify)g_variant_unref);
	g_object_unref(r);
	return best;
}

static gboolean answers_tls(const char *host, int port)
{
	GError *e = NULL;
	Conn *c = conn_open(host, port, port == 993 || port == 465, 8, &e);
	if (c) {
		conn_close(c);
		return TRUE;
	}
	g_clear_error(&e);
	return FALSE;
}

static gboolean lookup_domain(Account *a, const char *domain, GString *log, gboolean *oauth)
{
	const char *base = g_getenv("G4_MAIL_ISPDB");
	char *urls[] = {
		g_strdup_printf("https://autoconfig.%s/mail/config-v1.1.xml", domain),
		g_strdup_printf("https://%s/.well-known/autoconfig/mail/config-v1.1.xml", domain),
		g_strdup_printf("%s%s", base && *base ? base : "https://autoconfig.thunderbird.net/v1.1/", domain),
	};
	gboolean ok = FALSE;
	/* (with a test ISPDB, only it) */
	for (gsize i = base && *base ? 2 : 0; i < G_N_ELEMENTS(urls) && !ok; i++) {
		char *xml = https_get(urls[i], log);
		if (xml)
			ok = apply_config(a, xml, oauth);
		g_free(xml);
	}
	for (gsize i = 0; i < G_N_ELEMENTS(urls); i++)
		g_free(urls[i]);
	return ok;
}

gboolean autoconfig_find(Account *a, GString *log, GError **err)
{
	char *domain = domain_of(a->email);
	if (!domain) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "“%s” isn’t an email address.", a->email ? a->email : "");
		return FALSE;
	}
	const Provider *p = provider_for_email(a->email);
	if (p && p->imap_host) {
		use_provider(a, p);
		g_free(domain);
		return TRUE;
	}
	gboolean oauth = FALSE;
	gboolean ok = lookup_domain(a, domain, log, &oauth);
	if (!ok && !g_getenv("G4_MAIL_ISPDB")) {
		/* where the domain's mail goes */
		char *mx = mx_of(domain);
		if (mx) {
			char *mb = base_domain(mx);
			if (log)
				g_string_append_printf(log, "MX: %s\n", mx);
			static const struct { const char *mx, *id; } KNOWN[] = {
				{"google.com", "gmail"}, {"googlemail.com", "gmail"}, {"outlook.com", "outlook"},
				{"messagingengine.com", "fastmail"}, {"icloud.com", "icloud"}, {"yahoodns.net", "yahoo"},
			};
			for (gsize i = 0; i < G_N_ELEMENTS(KNOWN) && !ok; i++)
				if (!strcmp(mb, KNOWN[i].mx)) {
					use_provider(a, provider_by_id(KNOWN[i].id));
					/* (Google's and Microsoft's own domains save sent mail; a hosted domain does too) */
					ok = TRUE;
				}
			if (!ok && strcmp(mb, domain))
				ok = lookup_domain(a, mb, log, &oauth);
			g_free(mb);
			g_free(mx);
		}
	}
	if (!ok && !oauth) {
		/* a guess, which must answer TLS with a good certificate */
		const char *in[] = {"imap", "mail"}, *out[] = {"smtp", "mail"};
		for (gsize i = 0; i < G_N_ELEMENTS(in) && !a->imap_host; i++) {
			char *h = g_strdup_printf("%s.%s", in[i], domain);
			if (answers_tls(h, 993)) {
				a->imap_host = h;
				a->imap_port = 993;
				a->imap_sec = SEC_TLS;
			} else {
				g_free(h);
			}
		}
		for (gsize i = 0; i < G_N_ELEMENTS(out) && a->imap_host && !a->smtp_host; i++) {
			char *h = g_strdup_printf("%s.%s", out[i], domain);
			if (answers_tls(h, 465)) {
				a->smtp_host = h;
				a->smtp_port = 465;
				a->smtp_sec = SEC_TLS;
			} else if (answers_tls(h, 587)) {
				a->smtp_host = h;
				a->smtp_port = 587;
				a->smtp_sec = SEC_STARTTLS;
			} else {
				g_free(h);
			}
		}
		ok = a->imap_host && a->smtp_host;
		if (ok) {
			g_free(a->imap_user);
			g_free(a->smtp_user);
			a->imap_user = g_strdup(a->email);
			a->smtp_user = g_strdup(a->email);
		}
		if (log)
			g_string_append_printf(log, "guessing: %s\n", ok ? "found servers" : "nothing answered");
	}
	if (!ok)
		g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO,
			    oauth ? "Your provider only lets mail programs sign in through its own web page (OAuth2), which Mail can’t do yet."
				  : "Mail couldn’t find the settings for %s. Enter them below.", domain);
	g_free(domain);
	return ok;
}

/* ---- Logging in ---- */

/* The password, or an access token: NULL with err (a sign-in that has ended, no network)
 * only for the latter; a missing password is imap_connect's to report. */
static char *credential(Account *a, gboolean force, gboolean *fresh, GError **err)
{
	if (fresh)
		*fresh = FALSE;
	return a->oauth ? oauth_access_token(a, force, fresh, err) : secret_lookup(a->id);
}

/* A token the server refused after Mail had kept it a while: revoked, or the clock was
 * off. One more try with a fresh one; refused again, the sign-in has ended. */
static void signin_ended(Account *a, GError *e)
{
	if (a->oauth && e && e->domain == MAIL_ERROR && e->code == MAIL_ERR_AUTH) {
		e->code = MAIL_ERR_SIGNIN;
		char *m = g_strdup_printf("%s refused Mail’s sign-in for %s: %s", oauth_name(oauth_service_for(a)), a->email,
					  e->message);
		g_free(e->message);
		e->message = m;
		oauth_forget(a->id);
	}
}

Imap *account_imap_connect(Account *a, GError **err)
{
	const char *user = a->imap_user && *a->imap_user ? a->imap_user : a->email;
	gboolean fresh = FALSE;
	GError *e = NULL;
	char *secret = credential(a, FALSE, &fresh, &e);
	Imap *im = NULL;
	if (secret || !a->oauth)
		im = imap_connect(a->imap_host, a->imap_port, a->imap_sec == SEC_TLS, user, secret, a->oauth, &e);
	if (!im && a->oauth && secret && !fresh && e && e->code == MAIL_ERR_AUTH) {
		dbg("%s: the kept token was refused: a new one", a->id);
		g_clear_error(&e);
		wipe_free(secret);
		secret = credential(a, TRUE, &fresh, &e);
		if (secret)
			im = imap_connect(a->imap_host, a->imap_port, a->imap_sec == SEC_TLS, user, secret, TRUE, &e);
	}
	wipe_free(secret);
	if (!im) {
		signin_ended(a, e);
		g_propagate_error(err, e);
	}
	return im;
}

gboolean account_smtp(Account *a, GPtrArray *rcpts, GBytes *msg, GError **err)
{
	const char *user = a->smtp_user && *a->smtp_user ? a->smtp_user : a->email;
	gboolean fresh = FALSE, ok = FALSE;
	GError *e = NULL;
	for (int round = 0; round < 2; round++) {
		char *secret = credential(a, round > 0, &fresh, &e);
		if (!secret && a->oauth)
			break;
		ok = msg ? smtp_send(a->smtp_host, a->smtp_port, a->smtp_sec == SEC_TLS, user, secret, a->oauth, a->email, rcpts, msg, &e)
			 : smtp_check(a->smtp_host, a->smtp_port, a->smtp_sec == SEC_TLS, user, secret, a->oauth, &e);
		wipe_free(secret);
		if (ok || !a->oauth || fresh || !e || e->code != MAIL_ERR_AUTH)
			break;
		dbg("%s: the kept token was refused by SMTP: a new one", a->id);
		g_clear_error(&e);
	}
	if (!ok) {
		signin_ended(a, e);
		g_propagate_error(err, e);
	}
	return ok;
}

/* ---- Passwords ---- */

#ifdef HAVE_LIBSECRET
static const SecretSchema *schema(void)
{
	static const SecretSchema s = {
		"org.g4linux.Mail", SECRET_SCHEMA_NONE,
		{{"account", SECRET_SCHEMA_ATTRIBUTE_STRING}, {NULL, 0}},
		0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	};
	return &s;
}

static gboolean keyring_ok(void)
{
	static int ok = -1;
	if (ok < 0) {
		SecretService *s = secret_service_get_sync(SECRET_SERVICE_NONE, NULL, NULL);
		ok = s != NULL;
		if (s)
			g_object_unref(s);
	}
	return ok;
}
#endif

static char *pw_path(void)
{
	return g_build_filename(dir_data(), "passwords", NULL);
}

/* "id<TAB>base64\n" lines (base64 only so that any character survives) */
static GHashTable *pw_read(void)
{
	GHashTable *t = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)wipe_free);
	char *path = pw_path(), *data = NULL;
	gsize n = 0;
	if (g_file_get_contents(path, &data, &n, NULL)) {
		gchar **lines = g_strsplit(data, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			char *tab = strchr(lines[i], '\t');
			if (!tab)
				continue;
			*tab = 0;
			gsize bl;
			guchar *b = g_base64_decode(tab + 1, &bl);
			char *pw = g_strndup((char *)b, bl);
			memset(b, 0, bl);
			g_free(b);
			g_hash_table_insert(t, g_strdup(lines[i]), pw);
			memset(tab + 1, 0, strlen(tab + 1));
		}
		g_strfreev(lines);
		memset(data, 0, n);
		g_free(data);
	}
	g_free(path);
	return t;
}

static gboolean pw_write(GHashTable *t, GError **err)
{
	GString *o = g_string_new(NULL);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, t);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		char *b = g_base64_encode(v, strlen(v));
		g_string_append_printf(o, "%s\t%s\n", (char *)k, b);
		wipe_free(b);
	}
	char *path = pw_path();
	gboolean ok = g_file_set_contents_full(path, o->str, o->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, err);
	g_chmod(path, 0600);
	g_free(path);
	memset(o->str, 0, o->len);
	g_string_free(o, TRUE);
	return ok;
}

static GMutex pw_lock;

#ifdef HAVE_KEYCHAIN
/* The login keychain, when its service runs: there and nowhere else (it moved the old
 * file's passwords in at its first unlock). Locked, a password reads as missing. */
static gboolean keychain_ok(void)
{
	return kc_state() >= 0;
}
#endif

gboolean secret_store(const char *id, const char *password, GError **err)
{
	return secret_store_labelled(id, password, "Mail account", err);
}

gboolean secret_store_labelled(const char *id, const char *password, const char *label_kc, GError **err)
{
	(void)label_kc;   /* (the login keychain shows it in Passwords) */
#ifdef HAVE_KEYCHAIN
	if (keychain_ok()) {
		int r = kc_set("mail", id, "", label_kc, password);
		if (r != KC_OK)
			g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "The password couldn’t be kept: %s.", kc_strerror(r));
		return r == KC_OK;
	}
#endif
#ifdef HAVE_LIBSECRET
	if (keyring_ok()) {
		char *label = g_strdup_printf("Mail account %s", id);
		gboolean ok = secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, label, password, NULL, err,
							 "account", id, NULL);
		g_free(label);
		return ok;
	}
#endif
	g_mutex_lock(&pw_lock);
	GHashTable *t = pw_read();
	g_hash_table_insert(t, g_strdup(id), g_strdup(password));
	gboolean ok = pw_write(t, err);
	g_hash_table_unref(t);
	g_mutex_unlock(&pw_lock);
	return ok;
}

char *secret_lookup(const char *id)
{
#ifdef HAVE_KEYCHAIN
	if (keychain_ok()) {
		char *s = kc_get("mail", id, "", NULL);
		char *r = g_strdup(s);
		kc_free_secret(s);
		return r;
	}
#endif
#ifdef HAVE_LIBSECRET
	if (keyring_ok()) {
		char *p = secret_password_lookup_sync(schema(), NULL, NULL, "account", id, NULL);
		char *r = g_strdup(p);
		if (p)
			secret_password_free(p);
		return r;
	}
#endif
	g_mutex_lock(&pw_lock);
	GHashTable *t = pw_read();
	char *p = g_strdup(g_hash_table_lookup(t, id));
	g_hash_table_unref(t);
	g_mutex_unlock(&pw_lock);
	return p;
}

void secret_forget(const char *id)
{
#ifdef HAVE_KEYCHAIN
	if (keychain_ok()) {
		kc_delete("mail", id, "");
		return;
	}
#endif
#ifdef HAVE_LIBSECRET
	if (keyring_ok()) {
		secret_password_clear_sync(schema(), NULL, NULL, "account", id, NULL);
		return;
	}
#endif
	g_mutex_lock(&pw_lock);
	GHashTable *t = pw_read();
	if (g_hash_table_remove(t, id))
		pw_write(t, NULL);
	g_hash_table_unref(t);
	g_mutex_unlock(&pw_lock);
}

const char *secret_where(void)
{
	return secret_where_kind(FALSE);
}

const char *secret_where_kind(gboolean signin)
{
	const char *what = signin ? "sign-in" : "password";
#ifdef HAVE_KEYCHAIN
	if (keychain_ok())
		return signin ? "Your sign-in is kept with your login passwords (Passwords)."
			      : "Your password is kept with your login passwords (Passwords).";
#endif
#ifdef HAVE_LIBSECRET
	if (keyring_ok())
		return signin ? "Your sign-in is kept in your keyring." : "Your password is kept in your keyring.";
#endif
	static char *s[2];
	if (!s[signin]) {
		char *p = pw_path();
		char *home = g_strdup(g_get_home_dir());
		const char *shown = g_str_has_prefix(p, home) ? p + strlen(home) : p;
		s[signin] = g_strdup_printf("There’s no keyring on this computer, so your %s is kept in ~%s, a file only you "
					    "can read. It isn’t encrypted: programs you run can read it.", what, shown);
		g_free(p);
		g_free(home);
	}
	return s[signin];
}
