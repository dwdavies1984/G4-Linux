/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Connections: TCP with a time limit on everything, and TLS through OpenSSL.
 *
 * Every connection is encrypted: either TLS from the first byte (IMAPS 993, SMTPS 465)
 * or STARTTLS before anything else is said (143, 587), and if the server won't
 * start TLS the connection ends there; Mail never falls back to plain text. The
 * certificate is always checked: against the system's authorities, and for the host
 * name asked for. A certificate that fails is refused before a single byte of ours
 * is sent, and kept (for this thread) so the window can show it in the warning
 * sheet; only someone choosing "Trust" there can make Mail accept that exact
 * certificate (by its SHA-256 fingerprint) for that one server and port.
 *
 * The key exchange is OpenSSL's choice: on G4 Linux (OpenSSL 4) that is the hybrid
 * post-quantum X25519MLKEM768 wherever the server offers it, as it does by default.
 * TLS 1.2 is the oldest accepted. */
#include "mail.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <unistd.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>

#define MAX_LINE (16 << 20)

struct Conn {
	int fd;
	SSL *ssl;
	char *host;
	int port;
	char buf[16384];
	gsize pos, len;
	int timeout_ms;
	int wake[2];
	gint woken;
	char summary[160];
};

GQuark mail_error_quark(void)
{
	return g_quark_from_static_string("g4-mail-error");
}

static SSL_CTX *ctx;
static GMutex trust_lock;
static GPrivate last_cert = G_PRIVATE_INIT((GDestroyNotify)cert_info_free);

static int first_error_idx = -1;

/* Each problem OpenSSL finds with the certificate is noted (the first one is the one
 * shown) and the handshake carries on, so the certificate can be shown in the sheet.
 * handshake() refuses it afterwards, before anything of ours is sent. */
static int verify_cb(int ok, X509_STORE_CTX *x)
{
	if (!ok) {
		SSL *s = X509_STORE_CTX_get_ex_data(x, SSL_get_ex_data_X509_STORE_CTX_idx());
		if (s && !SSL_get_ex_data(s, first_error_idx))
			SSL_set_ex_data(s, first_error_idx, GINT_TO_POINTER(X509_STORE_CTX_get_error(x)));
	}
	return 1;
}

static SSL_CTX *tls_ctx(void)
{
	static gsize once;
	if (g_once_init_enter(&once)) {
		SSL_CTX *c = SSL_CTX_new(TLS_client_method());
		SSL_CTX_set_min_proto_version(c, TLS1_2_VERSION);
		SSL_CTX_set_default_verify_paths(c);
		first_error_idx = SSL_get_ex_new_index(0, NULL, NULL, NULL, NULL);
		SSL_CTX_set_verify(c, SSL_VERIFY_PEER, verify_cb);
		SSL_CTX_set_mode(c, SSL_MODE_AUTO_RETRY);
		SSL_CTX_set_options(c, SSL_OP_NO_COMPRESSION | SSL_OP_NO_RENEGOTIATION);
		ctx = c;
		g_once_init_leave(&once, 1);
	}
	return ctx;
}

void cert_info_free(CertInfo *c)
{
	if (!c)
		return;
	g_free(c->host);
	g_free(c->subject);
	g_free(c->issuer);
	g_free(c->names);
	g_free(c->not_before);
	g_free(c->not_after);
	g_free(c->sha256);
	g_free(c->problem);
	g_free(c);
}

CertInfo *cert_info_copy(const CertInfo *c)
{
	if (!c)
		return NULL;
	CertInfo *n = g_new0(CertInfo, 1);
	n->host = g_strdup(c->host);
	n->port = c->port;
	n->subject = g_strdup(c->subject);
	n->issuer = g_strdup(c->issuer);
	n->names = g_strdup(c->names);
	n->not_before = g_strdup(c->not_before);
	n->not_after = g_strdup(c->not_after);
	n->sha256 = g_strdup(c->sha256);
	n->problem = g_strdup(c->problem);
	n->verify_error = c->verify_error;
	return n;
}

CertInfo *conn_take_cert_problem(void)
{
	CertInfo *c = g_private_get(&last_cert);
	CertInfo *r = cert_info_copy(c);
	g_private_replace(&last_cert, NULL);
	return r;
}

/* ---- Trusted exceptions: host:port and the fingerprint someone chose to trust ---- */

static char *trust_path(void)
{
	return g_build_filename(dir_config(), "trusted-certificates", NULL);
}

gboolean tls_is_trusted(const char *host, int port, const char *sha256)
{
	g_mutex_lock(&trust_lock);
	char *path = trust_path(), *data = NULL;
	gboolean ok = FALSE;
	if (g_file_get_contents(path, &data, NULL, NULL)) {
		char *want = g_strdup_printf("%s:%d %s", host, port, sha256);
		gchar **lines = g_strsplit(data, "\n", -1);
		for (int i = 0; lines[i] && !ok; i++)
			ok = !g_ascii_strcasecmp(g_strstrip(lines[i]), want);
		g_strfreev(lines);
		g_free(want);
	}
	g_free(data);
	g_free(path);
	g_mutex_unlock(&trust_lock);
	return ok;
}

void tls_trust(const char *host, int port, const char *sha256)
{
	g_mutex_lock(&trust_lock);
	char *path = trust_path(), *data = NULL;
	g_file_get_contents(path, &data, NULL, NULL);
	/* one exception per server: a new choice replaces the old */
	GString *o = g_string_new(NULL);
	char *prefix = g_strdup_printf("%s:%d ", host, port);
	gchar **lines = g_strsplit(data ? data : "", "\n", -1);
	for (int i = 0; lines[i]; i++)
		if (*lines[i] && !g_str_has_prefix(lines[i], prefix))
			g_string_append_printf(o, "%s\n", lines[i]);
	g_string_append_printf(o, "%s%s\n", prefix, sha256);
	g_file_set_contents_full(path, o->str, o->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
	g_strfreev(lines);
	g_string_free(o, TRUE);
	g_free(prefix);
	g_free(data);
	g_free(path);
	g_mutex_unlock(&trust_lock);
}

/* ---- Certificates in words ---- */

static char *bio_string(BIO *b)
{
	char *d = NULL;
	long n = BIO_get_mem_data(b, &d);
	char *s = n > 0 ? g_strndup(d, n) : g_strdup("");
	BIO_free(b);
	return s;
}

static char *name_string(const X509_NAME *n)
{
	BIO *b = BIO_new(BIO_s_mem());
	X509_NAME_print_ex(b, n, 0, XN_FLAG_ONELINE & ~ASN1_STRFLGS_ESC_MSB);
	return bio_string(b);
}

static char *time_string(const ASN1_TIME *t)
{
	BIO *b = BIO_new(BIO_s_mem());
	ASN1_TIME_print(b, t);
	return bio_string(b);
}

static CertInfo *describe(X509 *x, const char *host, int port, long err)
{
	CertInfo *c = g_new0(CertInfo, 1);
	c->host = g_strdup(host);
	c->port = port;
	c->verify_error = (int)err;
	if (x) {
		c->subject = name_string(X509_get_subject_name(x));
		c->issuer = name_string(X509_get_issuer_name(x));
		c->not_before = time_string(X509_get0_notBefore(x));
		c->not_after = time_string(X509_get0_notAfter(x));
		unsigned char md[EVP_MAX_MD_SIZE];
		unsigned int n = 0;
		X509_digest(x, EVP_sha256(), md, &n);
		GString *fp = g_string_new(NULL);
		for (unsigned i = 0; i < n; i++)
			g_string_append_printf(fp, "%s%02X", i ? ":" : "", md[i]);
		c->sha256 = g_string_free(fp, FALSE);
		GENERAL_NAMES *sans = X509_get_ext_d2i(x, NID_subject_alt_name, NULL, NULL);
		GString *names = g_string_new(NULL);
		for (int i = 0; sans && i < sk_GENERAL_NAME_num(sans) && i < 20; i++) {
			const GENERAL_NAME *g = sk_GENERAL_NAME_value(sans, i);
			if (g->type == GEN_DNS) {
				const unsigned char *d = ASN1_STRING_get0_data(g->d.dNSName);
#if OPENSSL_VERSION_NUMBER >= 0x40100000L
				int l = (int)ASN1_STRING_get_length(g->d.dNSName);
#else
				int l = ASN1_STRING_length(g->d.dNSName);
#endif
				char *s = g_strndup((const char *)d, l);
				if (g_utf8_validate(s, -1, NULL))
					g_string_append_printf(names, "%s%s", names->len ? ", " : "", s);
				g_free(s);
			}
		}
		if (sans)
			GENERAL_NAMES_free(sans);
		c->names = g_string_free(names, FALSE);
	}
	switch (err) {
	case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:
		c->problem = g_strdup("The certificate is signed by the server itself, not by an authority Mail trusts.");
		break;
	case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN:
	case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
	case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT:
	case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE:
		c->problem = g_strdup("The certificate was issued by an authority Mail doesn’t know.");
		break;
	case X509_V_ERR_CERT_HAS_EXPIRED:
		c->problem = g_strdup_printf("The certificate expired (%s).", c->not_after ? c->not_after : "");
		break;
	case X509_V_ERR_CERT_NOT_YET_VALID:
		c->problem = g_strdup_printf("The certificate isn’t valid yet (from %s). Is the clock right?",
					     c->not_before ? c->not_before : "");
		break;
	case X509_V_ERR_HOSTNAME_MISMATCH:
		c->problem = g_strdup_printf("The certificate is for “%s”, not “%s”.",
					     c->names && *c->names ? c->names : c->subject ? c->subject : "another server", host);
		break;
	case X509_V_ERR_CERT_REVOKED:
		c->problem = g_strdup("The certificate has been revoked.");
		break;
	case -1:
		c->problem = g_strdup("The server didn’t present a certificate.");
		break;
	default:
		c->problem = g_strdup_printf("The certificate couldn’t be checked: %s.", X509_verify_cert_error_string(err));
	}
	return c;
}

/* ---- Waiting ---- */

/* Wait until fd is ready (events) or the time's up or we're woken. */
static gboolean wait_fd(Conn *c, short events, int timeout_ms, GError **err)
{
	struct pollfd p[2] = {{c->fd, events, 0}, {c->wake[0], POLLIN, 0}};
	gint64 until = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
	for (;;) {
		if (g_atomic_int_get(&c->woken)) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_CANCELLED, "Stopped.");
			return FALSE;
		}
		gint64 left = (until - g_get_monotonic_time()) / 1000;
		if (left <= 0) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_TIMEOUT, "%s didn’t answer in time.", c->host);
			return FALSE;
		}
		int r = poll(p, 2, (int)MIN(left, 1000000));
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "%s", g_strerror(errno));
			return FALSE;
		}
		if (p[1].revents) {
			char b[16];
			while (read(c->wake[0], b, sizeof b) > 0)
				;
			g_atomic_int_set(&c->woken, 1);
			continue;
		}
		if (p[0].revents)
			return TRUE;
	}
}

void conn_wake(Conn *c)
{
	if (!c)
		return;
	g_atomic_int_set(&c->woken, 1);
	if (write(c->wake[1], "x", 1) < 0) {
		/* the flag alone will do */
	}
}

gboolean conn_woken(Conn *c)
{
	return c && g_atomic_int_get(&c->woken);
}

/* ---- Connecting ---- */

static int tcp_connect(Conn *c, int timeout_ms, GError **err)
{
	struct addrinfo hints = {0}, *res = NULL;
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_ADDRCONFIG;
	char port[16];
	g_snprintf(port, sizeof port, "%d", c->port);
	int r = getaddrinfo(c->host, port, &hints, &res);
	if (r) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "Can’t find the server “%s” (%s).", c->host, gai_strerror(r));
		return -1;
	}
	int last = ECONNREFUSED;
	for (struct addrinfo *a = res; a; a = a->ai_next) {
		int fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, a->ai_protocol);
		if (fd < 0)
			continue;
		if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
			freeaddrinfo(res);
			return fd;
		}
		if (errno != EINPROGRESS) {
			last = errno;
			close(fd);
			continue;
		}
		c->fd = fd;
		GError *e = NULL;
		if (!wait_fd(c, POLLOUT, timeout_ms, &e)) {
			close(fd);
			c->fd = -1;
			if (e->code == MAIL_ERR_CANCELLED) {
				g_propagate_error(err, e);
				freeaddrinfo(res);
				return -1;
			}
			g_error_free(e);
			last = ETIMEDOUT;
			continue;
		}
		int soerr = 0;
		socklen_t sl = sizeof soerr;
		getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl);
		if (!soerr) {
			freeaddrinfo(res);
			return fd;
		}
		last = soerr;
		close(fd);
		c->fd = -1;
	}
	freeaddrinfo(res);
	g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "Can’t connect to %s (port %d): %s.", c->host, c->port, g_strerror(last));
	return -1;
}

static void ssl_error(GError **err, int code, const char *what, Conn *c)
{
	unsigned long e = ERR_get_error();
	char buf[256] = "";
	if (e)
		ERR_error_string_n(e, buf, sizeof buf);
	ERR_clear_error();
	g_set_error(err, MAIL_ERROR, code, "%s with %s failed%s%s.", what, c->host, *buf ? ": " : "", buf);
}

static gboolean handshake(Conn *c, GError **err)
{
	SSL *s = SSL_new(tls_ctx());
	if (!s) {
		ssl_error(err, MAIL_ERR_TLS, "Starting TLS", c);
		return FALSE;
	}
	if (g_hostname_is_ip_address(c->host)) {
		X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(s), c->host);
	} else {
		SSL_set_tlsext_host_name(s, c->host);
		X509_VERIFY_PARAM_set1_host(SSL_get0_param(s), c->host, 0);
	}
	SSL_set_fd(s, c->fd);
	c->ssl = s;
	for (;;) {
		ERR_clear_error();
		int r = SSL_connect(s);
		if (r == 1)
			break;
		int e = SSL_get_error(s, r);
		if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
			if (!wait_fd(c, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, c->timeout_ms, err))
				return FALSE;
			continue;
		}
		ssl_error(err, MAIL_ERR_TLS, "The secure connection", c);
		return FALSE;
	}
	/* The certificate: present, and trusted or chosen. */
	X509 *peer = SSL_get1_peer_certificate(s);
	long v = peer ? SSL_get_verify_result(s) : -1;
	long first = GPOINTER_TO_INT(SSL_get_ex_data(s, first_error_idx));
	if (peer && first)
		v = first;
	if (v != X509_V_OK) {
		CertInfo *ci = describe(peer, c->host, c->port, v);
		gboolean ok = peer && ci->sha256 && tls_is_trusted(c->host, c->port, ci->sha256);
		if (!ok) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_CERT, "Mail can’t verify the identity of “%s”. %s", c->host, ci->problem);
			g_private_replace(&last_cert, ci);
			X509_free(peer);
			return FALSE;
		}
		dbg("%s:%d: certificate not trusted by the system, but chosen by its fingerprint", c->host, c->port);
		cert_info_free(ci);
	}
	X509_free(peer);
	int nid = SSL_get_negotiated_group(s);
	const char *group = nid ? SSL_group_to_name(s, nid) : NULL;
	const char *ver = SSL_get_version(s);
	gboolean pq = group && (strstr(group, "MLKEM") || strstr(group, "mlkem") || strstr(group, "Kyber"));
	g_snprintf(c->summary, sizeof c->summary, "%s, %s%s, %s",
		   !strcmp(ver, "TLSv1.3") ? "TLS 1.3" : !strcmp(ver, "TLSv1.2") ? "TLS 1.2" : ver,
		   group ? group : "?", pq ? " (post-quantum)" : "", SSL_get_cipher_name(s));
	dbg("%s:%d: %s", c->host, c->port, c->summary);
	return TRUE;
}

Conn *conn_open(const char *host, int port, gboolean tls, int timeout_s, GError **err)
{
	Conn *c = g_new0(Conn, 1);
	c->fd = -1;
	c->host = g_strdup(host);
	c->port = port;
	c->timeout_ms = (timeout_s > 0 ? timeout_s : 60) * 1000;
	if (pipe2(c->wake, O_CLOEXEC | O_NONBLOCK) < 0) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "%s", g_strerror(errno));
		g_free(c->host);
		g_free(c);
		return NULL;
	}
	g_private_replace(&last_cert, NULL);
	int fd = tcp_connect(c, MIN(c->timeout_ms, 30000), err);
	if (fd < 0) {
		conn_close(c);
		return NULL;
	}
	c->fd = fd;
	if (tls && !handshake(c, err)) {
		conn_close(c);
		return NULL;
	}
	return c;
}

gboolean conn_starttls(Conn *c, GError **err)
{
	/* Anything the server sent after agreeing to start TLS was never protected;
	 * an attacker could have put it there. Refuse. */
	if (c->pos < c->len) {
		g_set_error(err, MAIL_ERROR, MAIL_ERR_TLS, "%s sent unexpected data before starting TLS.", c->host);
		return FALSE;
	}
	return handshake(c, err);
}

void conn_close(Conn *c)
{
	if (!c)
		return;
	if (c->ssl) {
		SSL_shutdown(c->ssl);
		SSL_free(c->ssl);
	}
	if (c->fd >= 0)
		close(c->fd);
	if (c->wake[0] > 0)
		close(c->wake[0]);
	if (c->wake[1] > 0)
		close(c->wake[1]);
	/* the buffer may have held a password on its way out, or a message on its way in */
	memset(c->buf, 0, sizeof c->buf);
	g_free(c->host);
	g_free(c);
}

const char *conn_tls_summary(Conn *c)
{
	return c && c->ssl ? c->summary : "no TLS";
}

/* ---- Reading and writing ---- */

gboolean conn_write(Conn *c, const void *buf, gsize n, GError **err)
{
	const char *p = buf;
	while (n > 0) {
		if (c->ssl) {
			ERR_clear_error();
			int r = SSL_write(c->ssl, p, (int)MIN(n, 1 << 20));
			if (r > 0) {
				p += r;
				n -= r;
				continue;
			}
			int e = SSL_get_error(c->ssl, r);
			if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
				if (!wait_fd(c, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, c->timeout_ms, err))
					return FALSE;
				continue;
			}
			ssl_error(err, MAIL_ERR_NET, "Sending", c);
			return FALSE;
		}
		ssize_t r = send(c->fd, p, n, MSG_NOSIGNAL);
		if (r > 0) {
			p += r;
			n -= r;
			continue;
		}
		if (r < 0 && (errno == EAGAIN || errno == EINTR)) {
			if (!wait_fd(c, POLLOUT, c->timeout_ms, err))
				return FALSE;
			continue;
		}
		g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "The connection to %s was lost (%s).", c->host, g_strerror(errno));
		return FALSE;
	}
	return TRUE;
}

gboolean conn_printf(Conn *c, GError **err, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	char *s = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	gboolean ok = conn_write(c, s, strlen(s), err);
	memset(s, 0, strlen(s));
	g_free(s);
	return ok;
}

/* More into the buffer. */
static gboolean fill(Conn *c, int timeout_ms, GError **err)
{
	if (c->pos >= c->len)
		c->pos = c->len = 0;
	for (;;) {
		if (c->ssl) {
			ERR_clear_error();
			int r = SSL_read(c->ssl, c->buf + c->len, sizeof c->buf - c->len);
			if (r > 0) {
				c->len += r;
				return TRUE;
			}
			int e = SSL_get_error(c->ssl, r);
			if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
				if (!wait_fd(c, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, timeout_ms, err))
					return FALSE;
				continue;
			}
			if (e == SSL_ERROR_ZERO_RETURN)
				g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "%s closed the connection.", c->host);
			else
				ssl_error(err, MAIL_ERR_NET, "Reading", c);
			return FALSE;
		}
		ssize_t r = recv(c->fd, c->buf + c->len, sizeof c->buf - c->len, 0);
		if (r > 0) {
			c->len += r;
			return TRUE;
		}
		if (r < 0 && (errno == EAGAIN || errno == EINTR)) {
			if (!wait_fd(c, POLLIN, timeout_ms, err))
				return FALSE;
			continue;
		}
		g_set_error(err, MAIL_ERROR, MAIL_ERR_NET, "%s closed the connection.", c->host);
		return FALSE;
	}
}

gboolean conn_read_line(Conn *c, GString *out, int timeout_ms, GError **err)
{
	if (timeout_ms < 0)
		timeout_ms = c->timeout_ms;
	g_string_truncate(out, 0);
	for (;;) {
		char *nl = c->pos < c->len ? memchr(c->buf + c->pos, '\n', c->len - c->pos) : NULL;
		if (nl) {
			gsize n = nl - (c->buf + c->pos);
			g_string_append_len(out, c->buf + c->pos, n);
			c->pos += n + 1;
			if (out->len && out->str[out->len - 1] == '\r')
				g_string_truncate(out, out->len - 1);
			return TRUE;
		}
		g_string_append_len(out, c->buf + c->pos, c->len - c->pos);
		c->pos = c->len;
		if (out->len > MAX_LINE) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "%s sent a line too long to read.", c->host);
			return FALSE;
		}
		if (!fill(c, timeout_ms, err))
			return FALSE;
	}
}

gboolean conn_read_bytes(Conn *c, GString *out, gsize n, GError **err)
{
	while (n > 0) {
		if (c->pos >= c->len && !fill(c, c->timeout_ms, err))
			return FALSE;
		gsize take = MIN(n, c->len - c->pos);
		g_string_append_len(out, c->buf + c->pos, take);
		c->pos += take;
		n -= take;
	}
	return TRUE;
}
