/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Talking to a CalDAV or CardDAV server: WebDAV requests over libsoup (its blocking
 * calls: this runs in the sync thread, never the window's), and the XML they answer
 * with, read by libxml2.
 *
 * The password is guarded: it goes only to the account's own server (and, for the big
 * providers, their other hosts: iCloud sends people on to p42-caldav.icloud.com), only
 * over HTTPS (or to this computer itself, or where the person agreed otherwise), and
 * redirects are followed here rather than by libsoup, so none can carry it elsewhere
 * or from HTTPS down to plain HTTP. TLS certificates are checked as libsoup does by
 * default (GIO's, against the system's certificate authorities). */
#include "dav.h"

#include <string.h>
#include <libsoup/soup.h>
#include <libxml/parser.h>
#include <libxml/tree.h>

#define NS_DAV "DAV:"
#define NS_CALDAV "urn:ietf:params:xml:ns:caldav"
#define NS_CARDDAV "urn:ietf:params:xml:ns:carddav"
#define NS_CS "http://calendarserver.org/ns/"
#define NS_ICAL "http://apple.com/ns/ical/"

#define MAX_REPLY (64 * 1024 * 1024)    /* a listing of a very big calendar is a few MB */
#define MAX_HOPS 5
#define BATCH 50                        /* items fetched per request */

G_DEFINE_QUARK(g4linux-dav-error-quark, dav_error)

struct DavClient {
	SoupSession *session;
	char *user, *password;
	Provider provider;
	gboolean insecure_ok;
	char *start[2];                 /* where to begin looking: CalDAV, CardDAV */
	char *home[2];                  /* the calendar and address book homes, once found */
	GPtrArray *hosts;               /* hosts the password may go to (".icloud.com": any under it) */
	char *auth;                     /* "Basic ..." */
};

typedef struct {
	guint status;
	GBytes *body;
	char *etag, *url;               /* url: where the answer finally came from */
} Reply;

static void reply_clear(Reply *r)
{
	g_clear_pointer(&r->body, g_bytes_unref);
	g_clear_pointer(&r->etag, g_free);
	g_clear_pointer(&r->url, g_free);
	r->status = 0;
}

void dav_collection_free(DavCollection *c)
{
	if (!c)
		return;
	g_free(c->href);
	g_free(c->name);
	g_free(c->color);
	g_free(c->ctag);
	g_free(c);
}

static void add_host_of(DavClient *c, const char *url)
{
	if (!url || !*url)
		return;
	g_autoptr(GUri) u = g_uri_parse(url, G_URI_FLAGS_ENCODED, NULL);
	if (u && g_uri_get_host(u))
		g_ptr_array_add(c->hosts, g_ascii_strdown(g_uri_get_host(u), -1));
}

DavClient *dav_client_new(const Account *a, const char *password)
{
	DavClient *c = g_new0(DavClient, 1);
	c->session = soup_session_new_with_options("user-agent", "G4Linux-Calendar-Contacts/1 (https://g4linux.com)",
						   "timeout", 60, "idle-timeout", 60, NULL);
	c->user = g_strdup(a->user);
	c->password = g_strdup(password ? password : "");
	c->provider = a->provider;
	c->insecure_ok = a->insecure_ok;
	c->start[DAV_CALDAV] = g_strdup(a->caldav);
	c->start[DAV_CARDDAV] = g_strdup(a->carddav);
	c->hosts = g_ptr_array_new_with_free_func(g_free);
	add_host_of(c, a->caldav);
	add_host_of(c, a->carddav);
	/* The providers' own other hosts. */
	if (a->provider == PROV_ICLOUD)
		g_ptr_array_add(c->hosts, g_strdup(".icloud.com"));
	else if (a->provider == PROV_FASTMAIL)
		g_ptr_array_add(c->hosts, g_strdup(".fastmail.com"));
	else if (a->provider == PROV_GOOGLE) {
		g_ptr_array_add(c->hosts, g_strdup(".googleusercontent.com"));
		g_ptr_array_add(c->hosts, g_strdup(".googleapis.com"));
	}
	g_autofree char *pair = g_strdup_printf("%s:%s", c->user, c->password);
	g_autofree char *b64 = g_base64_encode((const guchar *)pair, strlen(pair));
	c->auth = g_strconcat("Basic ", b64, NULL);
	memset(pair, 0, strlen(pair));
	return c;
}

void dav_client_free(DavClient *c)
{
	if (!c)
		return;
	g_object_unref(c->session);
	if (c->password)
		memset(c->password, 0, strlen(c->password));
	if (c->auth)
		memset(c->auth, 0, strlen(c->auth));
	g_free(c->password);
	g_free(c->auth);
	g_free(c->user);
	for (int i = 0; i < 2; i++) {
		g_free(c->start[i]);
		g_free(c->home[i]);
	}
	g_ptr_array_unref(c->hosts);
	g_free(c);
}

char *dav_resolve(const char *base, const char *href)
{
	if (!href)
		return NULL;
	if (!base)
		return g_strdup(href);
	char *out = g_uri_resolve_relative(base, href, G_URI_FLAGS_ENCODED, NULL);
	return out ? out : g_strdup(href);
}

static gboolean loopback(const char *host)
{
	if (!host)
		return FALSE;
	if (!g_ascii_strcasecmp(host, "localhost") || !strcmp(host, "::1") || !strcmp(host, "[::1]"))
		return TRUE;
	return g_str_has_prefix(host, "127.");
}

static gboolean host_trusted(DavClient *c, const char *host)
{
	if (!host)
		return FALSE;
	g_autofree char *h = g_ascii_strdown(host, -1);
	for (guint i = 0; i < c->hosts->len; i++) {
		const char *t = c->hosts->pdata[i];
		if (*t == '.' ? g_str_has_suffix(h, t) : !strcmp(h, t))
			return TRUE;
	}
	return FALSE;
}

/* Should this request carry the password? An error if it would go unencrypted. */
static gboolean auth_for(DavClient *c, GUri *u, gboolean *send, GError **err)
{
	*send = FALSE;
	const char *scheme = g_uri_get_scheme(u), *host = g_uri_get_host(u);
	if (!host_trusted(c, host))
		return TRUE;            /* asked without it: a 401 follows, and says so */
	if (g_ascii_strcasecmp(scheme, "https") && !loopback(host) && !c->insecure_ok) {
		g_set_error(err, DAV_ERROR, DAV_ERR_INSECURE,
			    "%s doesn't use an encrypted connection (https), so your password would be sent "
			    "where others could read it.", host);
		return FALSE;
	}
	*send = TRUE;
	return TRUE;
}

static const char *status_words(guint s)
{
	const char *w = soup_status_get_phrase(s);
	return w ? w : "";
}

/* Read the answer, up to MAX_REPLY. */
static GBytes *read_all(GInputStream *in, GError **err)
{
	GByteArray *buf = g_byte_array_new();
	guint8 chunk[65536];
	for (;;) {
		gssize n = g_input_stream_read(in, chunk, sizeof chunk, NULL, err);
		if (n < 0) {
			g_byte_array_unref(buf);
			return NULL;
		}
		if (n == 0)
			break;
		if (buf->len + (gsize)n > MAX_REPLY) {
			g_byte_array_unref(buf);
			g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "The server's answer was too big.");
			return NULL;
		}
		g_byte_array_append(buf, chunk, (guint)n);
	}
	return g_byte_array_free_to_bytes(buf);
}

static void friendly_network_error(GError **err, const char *host)
{
	if (!err || !*err)
		return;
	GError *e = *err;
	char *msg = NULL;
	if (e->domain == G_TLS_ERROR)
		msg = g_strdup_printf("The secure connection to %s couldn't be trusted (%s).", host, e->message);
	else if (e->domain == G_RESOLVER_ERROR)
		msg = g_strdup_printf("Couldn't find %s. Is the computer online?", host);
	else if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_TIMED_OUT))
		msg = g_strdup_printf("%s didn't answer in time.", host);
	else if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CONNECTION_REFUSED))
		msg = g_strdup_printf("%s refused the connection.", host);
	if (msg) {
		g_free(e->message);
		e->message = msg;
	}
}

/* One request, following redirects (follow) ourselves. The answer's status, body,
 * ETag and final URL go in r; err only for failures to talk at all. */
static gboolean request(DavClient *c, const char *method, const char *url, const char *depth,
			const char *ctype, const char *body, gsize len, const char *if_match,
			gboolean if_none_match, gboolean follow, Reply *r, GError **err)
{
	g_autofree char *at = g_strdup(url);
	for (int hop = 0; hop <= MAX_HOPS; hop++) {
		reply_clear(r);
		g_autoptr(GUri) u = g_uri_parse(at, G_URI_FLAGS_ENCODED, NULL);
		if (!u || !g_uri_get_host(u)) {
			g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "\"%s\" isn't a web address.", at);
			return FALSE;
		}
		gboolean send_auth;
		if (!auth_for(c, u, &send_auth, err))
			return FALSE;
		SoupMessage *msg = soup_message_new_from_uri(method, u);
		if (!msg) {
			g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "\"%s\" isn't a web address.", at);
			return FALSE;
		}
		soup_message_add_flags(msg, SOUP_MESSAGE_NO_REDIRECT);
		SoupMessageHeaders *h = soup_message_get_request_headers(msg);
		if (send_auth)
			soup_message_headers_replace(h, "Authorization", c->auth);
		if (depth)
			soup_message_headers_replace(h, "Depth", depth);
		if (if_match)
			soup_message_headers_replace(h, "If-Match", if_match);
		if (if_none_match)
			soup_message_headers_replace(h, "If-None-Match", "*");
		if (body) {
			GBytes *b = g_bytes_new(body, len);
			soup_message_set_request_body_from_bytes(msg, ctype, b);
			g_bytes_unref(b);
		}
		GError *e = NULL;
		GInputStream *in = soup_session_send(c->session, msg, NULL, &e);
		if (!in) {
			friendly_network_error(&e, g_uri_get_host(u));
			g_propagate_error(err, e);
			g_object_unref(msg);
			return FALSE;
		}
		r->body = read_all(in, &e);
		g_input_stream_close(in, NULL, NULL);
		g_object_unref(in);
		if (!r->body) {
			g_propagate_error(err, e);
			g_object_unref(msg);
			return FALSE;
		}
		r->status = soup_message_get_status(msg);
		SoupMessageHeaders *rh = soup_message_get_response_headers(msg);
		const char *etag = soup_message_headers_get_one(rh, "ETag");
		/* A weak ETag (W/"...") can't be used to guard a write. */
		r->etag = etag && !g_str_has_prefix(etag, "W/") ? g_strdup(etag) : NULL;
		r->url = g_strdup(at);
		const char *loc = soup_message_headers_get_one(rh, "Location");
		gboolean redirect = r->status == 301 || r->status == 302 || r->status == 303 ||
				    r->status == 307 || r->status == 308;
		if (!follow || !redirect || !loc) {
			g_object_unref(msg);
			return TRUE;
		}
		g_autofree char *next = dav_resolve(at, loc);
		g_object_unref(msg);
		g_autoptr(GUri) nu = g_uri_parse(next, G_URI_FLAGS_ENCODED, NULL);
		if (!nu) {
			g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "The server sent us to an address that isn't one.");
			return FALSE;
		}
		if (!g_ascii_strcasecmp(g_uri_get_scheme(u), "https") && g_ascii_strcasecmp(g_uri_get_scheme(nu), "https")) {
			g_set_error(err, DAV_ERROR, DAV_ERR_INSECURE,
				    "The server sent us from a secure address to one that isn't (%s).", next);
			return FALSE;
		}
		g_free(at);
		at = g_steal_pointer(&next);
	}
	g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "The server sent us round in circles (too many redirects).");
	return FALSE;
}

/* An HTTP error status as a GError. */
static gboolean status_ok(const Reply *r, const char *what, GError **err)
{
	if (r->status >= 200 && r->status < 300)
		return TRUE;
	g_autoptr(GUri) u = g_uri_parse(r->url, G_URI_FLAGS_ENCODED, NULL);
	const char *host = u ? g_uri_get_host(u) : "The server";
	if (r->status == 401)
		g_set_error(err, DAV_ERROR, DAV_ERR_AUTH, "%s turned down the user name or password.", host);
	else if (r->status == 412)
		g_set_error(err, DAV_ERROR, DAV_ERR_CONFLICT, "%s changed on the server meanwhile.", what);
	else if (r->status == 404 || r->status == 410)
		g_set_error(err, DAV_ERROR, DAV_ERR_NOT_FOUND, "%s isn't on the server.", what);
	else if (r->status == 403)
		g_set_error(err, DAV_ERROR, DAV_ERR_AUTH, "%s isn't allowed by %s (403 Forbidden).", what, host);
	else
		g_set_error(err, DAV_ERROR, DAV_ERR_SERVER, "%s: %s answered %u %s.", what, host, r->status,
			    status_words(r->status));
	return FALSE;
}

/* ---- The XML ---- */

static gboolean is(xmlNode *n, const char *ns, const char *name)
{
	return n && n->type == XML_ELEMENT_NODE && n->ns && n->ns->href &&
	       !strcmp((const char *)n->ns->href, ns) && !strcmp((const char *)n->name, name);
}

static xmlNode *child(xmlNode *n, const char *ns, const char *name)
{
	for (xmlNode *k = n ? n->children : NULL; k; k = k->next)
		if (is(k, ns, name))
			return k;
	return NULL;
}

static char *text(xmlNode *n)
{
	if (!n)
		return NULL;
	xmlChar *t = xmlNodeGetContent(n);
	char *out = g_strstrip(g_strdup((const char *)t));
	xmlFree(t);
	return out;
}

/* A <response> of a 207 Multi-Status. props holds those that came back with 200. */
typedef struct {
	char *href;
	guint status;           /* the response's own, if it gave one (404 for gone) */
	GPtrArray *props;       /* xmlNode* */
} Resp;

static void resp_free(Resp *r)
{
	g_free(r->href);
	g_ptr_array_unref(r->props);
	g_free(r);
}

static xmlNode *prop(Resp *r, const char *ns, const char *name)
{
	for (guint i = 0; i < r->props->len; i++)
		if (is(r->props->pdata[i], ns, name))
			return r->props->pdata[i];
	return NULL;
}

static guint parse_status(const char *s)
{
	/* "HTTP/1.1 200 OK" */
	const char *sp = s ? strchr(s, ' ') : NULL;
	return sp ? (guint)g_ascii_strtoull(sp + 1, NULL, 10) : 0;
}

static xmlDoc *parse_xml(GBytes *b, GError **err)
{
	gsize len;
	const char *data = g_bytes_get_data(b, &len);
	if (!data || !len || len > G_MAXINT) {
		g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "The server sent an empty answer.");
		return NULL;
	}
	/* No network, no entities expanded, no DTD loaded. */
	xmlDoc *doc = xmlReadMemory(data, (int)len, "reply.xml", NULL, XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
	if (!doc)
		g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "The server's answer wasn't readable XML.");
	return doc;
}

/* The responses of a multistatus document (Resp*), or NULL. */
static GPtrArray *multistatus(xmlDoc *doc, GError **err)
{
	xmlNode *root = xmlDocGetRootElement(doc);
	if (!is(root, NS_DAV, "multistatus")) {
		g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "The server's answer wasn't a WebDAV one.");
		return NULL;
	}
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)resp_free);
	for (xmlNode *n = root->children; n; n = n->next) {
		if (!is(n, NS_DAV, "response"))
			continue;
		Resp *r = g_new0(Resp, 1);
		r->props = g_ptr_array_new();
		r->href = text(child(n, NS_DAV, "href"));
		g_autofree char *st = text(child(n, NS_DAV, "status"));
		r->status = st ? parse_status(st) : 200;
		for (xmlNode *ps = n->children; ps; ps = ps->next) {
			if (!is(ps, NS_DAV, "propstat"))
				continue;
			g_autofree char *pst = text(child(ps, NS_DAV, "status"));
			guint code = pst ? parse_status(pst) : 200;
			xmlNode *p = child(ps, NS_DAV, "prop");
			if (code < 200 || code >= 300 || !p)
				continue;
			for (xmlNode *k = p->children; k; k = k->next)
				if (k->type == XML_ELEMENT_NODE)
					g_ptr_array_add(r->props, k);
		}
		if (r->href)
			g_ptr_array_add(out, r);
		else
			resp_free(r);
	}
	return out;
}

/* PROPFIND, and its responses. The document must outlive them: *doc. */
static GPtrArray *propfind(DavClient *c, const char *url, const char *depth, const char *body,
			   char **final_url, xmlDoc **doc, GError **err)
{
	Reply r = {0};
	if (!request(c, "PROPFIND", url, depth, "application/xml; charset=utf-8", body, strlen(body),
		     NULL, FALSE, TRUE, &r, err))
		return NULL;
	if (r.status != 207) {
		if (r.status >= 200 && r.status < 300)
			g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "%s isn't a WebDAV server.", url);
		else
			status_ok(&r, "The folder", err);
		reply_clear(&r);
		return NULL;
	}
	*doc = parse_xml(r.body, err);
	if (final_url)
		*final_url = g_strdup(r.url);
	reply_clear(&r);
	if (!*doc)
		return NULL;
	GPtrArray *out = multistatus(*doc, err);
	if (!out) {
		xmlFreeDoc(*doc);
		*doc = NULL;
	}
	return out;
}

/* Is this response the folder asked about itself? (Servers write hrefs differently.) */
static char *path_key(const char *base, const char *href)
{
	g_autofree char *abs = dav_resolve(base, href);
	g_autoptr(GUri) u = g_uri_parse(abs, G_URI_FLAGS_ENCODED, NULL);
	const char *path = u ? g_uri_get_path(u) : abs;
	char *p = g_uri_unescape_string(path, NULL);
	if (!p)
		p = g_strdup(path);
	gsize n = strlen(p);
	while (n > 1 && p[n - 1] == '/')
		p[--n] = 0;
	return p;
}

static gboolean same_place(const char *base, const char *a, const char *b)
{
	g_autofree char *ka = path_key(base, a), *kb = path_key(base, b);
	return !strcmp(ka, kb);
}

/* The href inside a property such as current-user-principal, made absolute. */
static char *prop_href(Resp *r, const char *ns, const char *name, const char *base)
{
	xmlNode *p = prop(r, ns, name);
	g_autofree char *h = text(child(p, NS_DAV, "href"));
	return h && *h ? dav_resolve(base, h) : NULL;
}

static const char PRINCIPAL_XML[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
	"<d:propfind xmlns:d=\"DAV:\"><d:prop><d:current-user-principal/></d:prop></d:propfind>";

static char *find_principal(DavClient *c, const char *url, GError **err)
{
	xmlDoc *doc = NULL;
	g_autofree char *final = NULL;
	g_autoptr(GPtrArray) rs = propfind(c, url, "0", PRINCIPAL_XML, &final, &doc, err);
	if (!rs)
		return NULL;
	char *out = NULL;
	for (guint i = 0; i < rs->len && !out; i++)
		out = prop_href(rs->pdata[i], NS_DAV, "current-user-principal", final);
	xmlFreeDoc(doc);
	return out;
}

static char *find_home(DavClient *c, DavKind kind, const char *principal, GError **err)
{
	const char *body = kind == DAV_CALDAV ?
		"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
		"<d:propfind xmlns:d=\"DAV:\" xmlns:c=\"" NS_CALDAV "\"><d:prop><c:calendar-home-set/></d:prop></d:propfind>" :
		"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
		"<d:propfind xmlns:d=\"DAV:\" xmlns:c=\"" NS_CARDDAV "\"><d:prop><c:addressbook-home-set/></d:prop></d:propfind>";
	xmlDoc *doc = NULL;
	g_autofree char *final = NULL;
	g_autoptr(GPtrArray) rs = propfind(c, principal, "0", body, &final, &doc, err);
	if (!rs)
		return NULL;
	char *out = NULL;
	for (guint i = 0; i < rs->len && !out; i++)
		out = kind == DAV_CALDAV ? prop_href(rs->pdata[i], NS_CALDAV, "calendar-home-set", final)
					 : prop_href(rs->pdata[i], NS_CARDDAV, "addressbook-home-set", final);
	xmlFreeDoc(doc);
	return out;
}

static const char COLLECTIONS_XML[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
	"<d:propfind xmlns:d=\"DAV:\" xmlns:c=\"" NS_CALDAV "\" xmlns:cs=\"" NS_CS "\" xmlns:ic=\"" NS_ICAL "\">"
	"<d:prop><d:resourcetype/><d:displayname/><cs:getctag/><ic:calendar-color/>"
	"<c:supported-calendar-component-set/><d:current-user-privilege-set/></d:prop></d:propfind>";

/* A response as a collection of the kind wanted, or NULL. */
static DavCollection *as_collection(Resp *r, DavKind kind, const char *base)
{
	xmlNode *rt = prop(r, NS_DAV, "resourcetype");
	if (!rt || !child(rt, kind == DAV_CALDAV ? NS_CALDAV : NS_CARDDAV, kind == DAV_CALDAV ? "calendar" : "addressbook"))
		return NULL;
	DavCollection *c = g_new0(DavCollection, 1);
	c->href = dav_resolve(base, r->href);
	c->name = text(prop(r, NS_DAV, "displayname"));
	if (c->name && !*c->name)
		g_clear_pointer(&c->name, g_free);
	c->ctag = text(prop(r, NS_CS, "getctag"));
	g_autofree char *col = text(prop(r, NS_ICAL, "calendar-color"));
	if (col && col[0] == '#' && strlen(col) >= 7) {
		col[7] = 0;
		c->color = g_ascii_strdown(col, -1);
	}
	c->events = c->todos = TRUE;
	xmlNode *comps = prop(r, NS_CALDAV, "supported-calendar-component-set");
	if (comps) {
		c->events = c->todos = FALSE;
		for (xmlNode *k = comps->children; k; k = k->next) {
			if (!is(k, NS_CALDAV, "comp"))
				continue;
			xmlChar *name = xmlGetProp(k, (const xmlChar *)"name");
			if (name && !g_ascii_strcasecmp((const char *)name, "VEVENT"))
				c->events = TRUE;
			if (name && !g_ascii_strcasecmp((const char *)name, "VTODO"))
				c->todos = TRUE;
			xmlFree(name);
		}
	}
	xmlNode *privs = prop(r, NS_DAV, "current-user-privilege-set");
	if (privs) {
		gboolean write = FALSE;
		for (xmlNode *p = privs->children; p; p = p->next) {
			if (!is(p, NS_DAV, "privilege"))
				continue;
			for (xmlNode *k = p->children; k; k = k->next)
				if (is(k, NS_DAV, "write") || is(k, NS_DAV, "write-content") || is(k, NS_DAV, "all"))
					write = TRUE;
		}
		c->readonly = !write;
	}
	return c;
}

static GPtrArray *list_collections(DavClient *c, DavKind kind, const char *home, gboolean self_too, GError **err)
{
	xmlDoc *doc = NULL;
	g_autofree char *final = NULL;
	g_autoptr(GPtrArray) rs = propfind(c, home, self_too ? "0" : "1", COLLECTIONS_XML, &final, &doc, err);
	if (!rs)
		return NULL;
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)dav_collection_free);
	for (guint i = 0; i < rs->len; i++) {
		Resp *r = rs->pdata[i];
		if (!self_too && same_place(final, r->href, final))
			continue;
		DavCollection *col = as_collection(r, kind, final);
		if (col)
			g_ptr_array_add(out, col);
	}
	xmlFreeDoc(doc);
	return out;
}

GPtrArray *dav_discover(DavClient *c, DavKind kind, GError **err)
{
	const char *start = c->start[kind];
	if (!start || !*start) {
		g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "No server address was given for %s.",
			    kind == DAV_CALDAV ? "calendars" : "contacts");
		return NULL;
	}
	GError *e = NULL;
	g_autofree char *principal = find_principal(c, start, &e);
	if (!principal && e && (e->code == DAV_ERR_AUTH || e->code == DAV_ERR_INSECURE || e->domain != DAV_ERROR)) {
		g_propagate_error(err, e);
		return NULL;
	}
	if (!principal) {
		/* RFC 6764: the server's /.well-known/ address leads to the right place. */
		g_clear_error(&e);
		g_autoptr(GUri) u = g_uri_parse(start, G_URI_FLAGS_ENCODED, NULL);
		if (u) {
			g_autofree char *wk = g_uri_join(G_URI_FLAGS_ENCODED, g_uri_get_scheme(u), NULL, g_uri_get_host(u),
							 g_uri_get_port(u), kind == DAV_CALDAV ? "/.well-known/caldav" : "/.well-known/carddav",
							 NULL, NULL);
			principal = find_principal(c, wk, &e);
			if (!principal && e && (e->code == DAV_ERR_AUTH || e->code == DAV_ERR_INSECURE)) {
				g_propagate_error(err, e);
				return NULL;
			}
			g_clear_error(&e);
		}
	}
	g_autofree char *home = principal ? find_home(c, kind, principal, &e) : NULL;
	if (e && (e->code == DAV_ERR_AUTH || e->code == DAV_ERR_INSECURE)) {
		g_propagate_error(err, e);
		return NULL;
	}
	g_clear_error(&e);
	if (!home)
		home = g_strdup(start);
	GPtrArray *found = list_collections(c, kind, home, FALSE, err);
	if (!found)
		return NULL;
	if (found->len == 0) {
		/* Perhaps the address given was a calendar or address book itself. */
		g_autoptr(GPtrArray) self = list_collections(c, kind, start, TRUE, NULL);
		for (guint i = 0; self && i < self->len; i++)
			g_ptr_array_add(found, g_steal_pointer(&self->pdata[i]));
	}
	g_free(c->home[kind]);
	c->home[kind] = g_strdup(home);
	return found;
}

DavCollection *dav_collection_info(DavClient *c, const char *href, GError **err)
{
	xmlDoc *doc = NULL;
	g_autofree char *final = NULL;
	g_autoptr(GPtrArray) rs = propfind(c, href, "0", COLLECTIONS_XML, &final, &doc, err);
	if (!rs)
		return NULL;
	DavCollection *out = NULL;
	for (guint i = 0; i < rs->len && !out; i++) {
		out = as_collection(rs->pdata[i], DAV_CALDAV, final);
		if (!out)
			out = as_collection(rs->pdata[i], DAV_CARDDAV, final);
	}
	xmlFreeDoc(doc);
	if (!out)
		g_set_error(err, DAV_ERROR, DAV_ERR_NOT_FOUND, "The calendar or address book isn't on the server.");
	return out;
}

static const char LIST_XML[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
	"<d:propfind xmlns:d=\"DAV:\"><d:prop><d:getetag/><d:resourcetype/></d:prop></d:propfind>";

GHashTable *dav_list(DavClient *c, const char *coll, GError **err)
{
	xmlDoc *doc = NULL;
	g_autofree char *final = NULL;
	g_autoptr(GPtrArray) rs = propfind(c, coll, "1", LIST_XML, &final, &doc, err);
	if (!rs)
		return NULL;
	GHashTable *out = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	for (guint i = 0; i < rs->len; i++) {
		Resp *r = rs->pdata[i];
		if (r->status >= 300 || same_place(final, r->href, final))
			continue;
		xmlNode *rt = prop(r, NS_DAV, "resourcetype");
		if (rt && child(rt, NS_DAV, "collection"))
			continue;
		char *etag = text(prop(r, NS_DAV, "getetag"));
		g_hash_table_replace(out, g_strdup(r->href), etag ? etag : g_strdup(""));
	}
	xmlFreeDoc(doc);
	return out;
}

/* Items one at a time, for servers without multiget. */
static gboolean fetch_each(DavClient *c, const char *coll, GPtrArray *hrefs, guint from, DavItemFunc fn,
			   gpointer user, GError **err)
{
	for (guint i = from; i < hrefs->len; i++) {
		g_autofree char *url = dav_resolve(coll, hrefs->pdata[i]);
		Reply r = {0};
		if (!request(c, "GET", url, NULL, NULL, NULL, 0, NULL, FALSE, TRUE, &r, err))
			return FALSE;
		if (r.status == 404 || r.status == 410) {
			reply_clear(&r);
			continue;
		}
		if (!status_ok(&r, "An item", err)) {
			reply_clear(&r);
			return FALSE;
		}
		gsize len;
		const char *data = g_bytes_get_data(r.body, &len);
		g_autofree char *copy = g_strndup(data ? data : "", len);
		fn(hrefs->pdata[i], r.etag ? r.etag : "", copy, len, user);
		reply_clear(&r);
	}
	return TRUE;
}

gboolean dav_fetch(DavClient *c, DavKind kind, const char *coll, GPtrArray *hrefs, DavItemFunc fn,
		   gpointer user, GError **err)
{
	for (guint from = 0; from < hrefs->len; from += BATCH) {
		GString *body = g_string_new("<?xml version=\"1.0\" encoding=\"utf-8\"?>");
		if (kind == DAV_CALDAV)
			g_string_append(body, "<c:calendar-multiget xmlns:d=\"DAV:\" xmlns:c=\"" NS_CALDAV "\">"
					      "<d:prop><d:getetag/><c:calendar-data/></d:prop>");
		else
			g_string_append(body, "<c:addressbook-multiget xmlns:d=\"DAV:\" xmlns:c=\"" NS_CARDDAV "\">"
					      "<d:prop><d:getetag/><c:address-data/></d:prop>");
		for (guint i = from; i < hrefs->len && i < from + BATCH; i++) {
			g_autofree char *h = g_markup_escape_text(hrefs->pdata[i], -1);
			g_string_append_printf(body, "<d:href>%s</d:href>", h);
		}
		g_string_append(body, kind == DAV_CALDAV ? "</c:calendar-multiget>" : "</c:addressbook-multiget>");
		Reply r = {0};
		gboolean ok = request(c, "REPORT", coll, "1", "application/xml; charset=utf-8", body->str, body->len,
				      NULL, FALSE, TRUE, &r, err);
		g_string_free(body, TRUE);
		if (!ok)
			return FALSE;
		if (r.status == 400 || r.status == 403 || r.status == 405 || r.status == 501) {
			reply_clear(&r);
			return fetch_each(c, coll, hrefs, from, fn, user, err);
		}
		if (r.status != 207) {
			status_ok(&r, "Fetching items", err);
			if (err && !*err)
				g_set_error(err, DAV_ERROR, DAV_ERR_PROTOCOL, "The server answered %u to a fetch.", r.status);
			reply_clear(&r);
			return FALSE;
		}
		xmlDoc *doc = parse_xml(r.body, err);
		reply_clear(&r);
		if (!doc)
			return FALSE;
		g_autoptr(GPtrArray) rs = multistatus(doc, err);
		if (!rs) {
			xmlFreeDoc(doc);
			return FALSE;
		}
		for (guint i = 0; i < rs->len; i++) {
			Resp *x = rs->pdata[i];
			xmlNode *d = kind == DAV_CALDAV ? prop(x, NS_CALDAV, "calendar-data") : prop(x, NS_CARDDAV, "address-data");
			if (x->status >= 300 || !d)
				continue;
			xmlChar *data = xmlNodeGetContent(d);
			g_autofree char *etag = text(prop(x, NS_DAV, "getetag"));
			if (data)
				fn(x->href, etag ? etag : "", (const char *)data, strlen((const char *)data), user);
			xmlFree(data);
		}
		xmlFreeDoc(doc);
	}
	return TRUE;
}

gboolean dav_put(DavClient *c, const char *href, const char *ctype, const char *data, gsize len,
		 const char *if_match, gboolean create, char **etag, GError **err)
{
	Reply r = {0};
	if (!request(c, "PUT", href, NULL, ctype, data, len, if_match && *if_match ? if_match : NULL,
		     create, FALSE, &r, err))
		return FALSE;
	gboolean ok = status_ok(&r, "An item", err);
	if (ok && etag)
		*etag = g_strdup(r.etag);
	reply_clear(&r);
	return ok;
}

gboolean dav_delete(DavClient *c, const char *href, const char *if_match, GError **err)
{
	Reply r = {0};
	if (!request(c, "DELETE", href, NULL, NULL, NULL, 0, if_match && *if_match ? if_match : NULL, FALSE,
		     FALSE, &r, err))
		return FALSE;
	gboolean ok = r.status == 404 || r.status == 410 || status_ok(&r, "An item", err);
	reply_clear(&r);
	return ok;
}

/* displayname and calendar-color, for inside a <d:prop>. */
static char *props_xml(const char *name, const char *color, gboolean calendar)
{
	GString *s = g_string_new("");
	if (name) {
		g_autofree char *n = g_markup_escape_text(name, -1);
		g_string_append_printf(s, "<d:displayname>%s</d:displayname>", n);
	}
	if (color && calendar) {
		g_autofree char *col = g_markup_escape_text(color, -1);
		g_string_append_printf(s, "<ic:calendar-color>%s</ic:calendar-color>", col);
	}
	return g_string_free(s, FALSE);
}

gboolean dav_make_calendar(DavClient *c, const char *name, const char *color, char **href, GError **err)
{
	if (!c->home[DAV_CALDAV]) {
		g_autoptr(GPtrArray) found = dav_discover(c, DAV_CALDAV, err);
		if (!found)
			return FALSE;
	}
	g_autofree char *id = g_uuid_string_random();
	g_autofree char *rel = g_strconcat(id, "/", NULL);
	g_autofree char *base = g_str_has_suffix(c->home[DAV_CALDAV], "/") ? g_strdup(c->home[DAV_CALDAV])
									   : g_strconcat(c->home[DAV_CALDAV], "/", NULL);
	g_autofree char *url = dav_resolve(base, rel);
	g_autofree char *props = props_xml(name, color, TRUE);
	g_autofree char *body = g_strdup_printf(
		"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
		"<c:mkcalendar xmlns:d=\"DAV:\" xmlns:c=\"" NS_CALDAV "\" xmlns:ic=\"" NS_ICAL "\"><d:set><d:prop>%s"
		"<c:supported-calendar-component-set><c:comp name=\"VEVENT\"/></c:supported-calendar-component-set>"
		"</d:prop></d:set></c:mkcalendar>", props);
	Reply r = {0};
	if (!request(c, "MKCALENDAR", url, NULL, "application/xml; charset=utf-8", body, strlen(body), NULL, FALSE,
		     FALSE, &r, err))
		return FALSE;
	gboolean ok = status_ok(&r, "The new calendar", err);
	reply_clear(&r);
	if (ok)
		*href = g_steal_pointer(&url);
	return ok;
}

gboolean dav_set_props(DavClient *c, const char *href, const char *name, const char *color, GError **err)
{
	g_autofree char *props = props_xml(name, color, TRUE);
	g_autofree char *body = g_strdup_printf(
		"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
		"<d:propertyupdate xmlns:d=\"DAV:\" xmlns:ic=\"" NS_ICAL "\"><d:set><d:prop>%s</d:prop></d:set></d:propertyupdate>", props);
	Reply r = {0};
	if (!request(c, "PROPPATCH", href, NULL, "application/xml; charset=utf-8", body, strlen(body), NULL, FALSE,
		     FALSE, &r, err))
		return FALSE;
	gboolean ok = status_ok(&r, "The calendar's name", err);
	reply_clear(&r);
	return ok;
}
