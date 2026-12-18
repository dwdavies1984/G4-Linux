/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Writing messages: RFC 5322 headers (RFC 2047 for anything not ASCII, folded to
 * 78 columns), plain text in UTF-8 (quoted-printable when it isn't plain ASCII with
 * short lines), and attachments in base64 with RFC 2231 file names. Every line ends
 * in CRLF. Nothing about the computer it was written on goes in: no host name, no
 * program name, no time zone beyond the Date's offset. */
#include "mail.h"

void attach_free(Attach *a)
{
	if (!a)
		return;
	g_free(a->path);
	if (a->data)
		g_bytes_unref(a->data);
	g_free(a->name);
	g_free(a->type);
	g_free(a);
}

static gboolean is_ascii(const char *s)
{
	return !str_has_8bit(s, -1);
}

/* Encoded words of UTF-8 (B encoding), each at most 75 characters, folded. `used`
 * is how much of the first line is already taken. */
static void append_encoded(GString *o, const char *s, int used)
{
	int col = used;
	const char *p = s;
	gboolean first = TRUE;
	while (*p) {
		int room = (78 - col - 12) / 4 * 3;
		if (room < 12) {
			g_string_append(o, "\r\n ");
			col = 1;
			room = (78 - col - 12) / 4 * 3;
		}
		if (room > 45)
			room = 45;
		/* take whole characters only */
		const char *q = p;
		while (*q) {
			const char *n = g_utf8_next_char(q);
			if (n - p > room)
				break;
			q = n;
		}
		if (q == p)
			q = g_utf8_next_char(p);
		char *b = g_base64_encode((const guchar *)p, q - p);
		if (!first) {
			g_string_append(o, "\r\n ");
			col = 1;
		}
		g_string_append_printf(o, "=?UTF-8?B?%s?=", b);
		col += 12 + strlen(b);
		g_free(b);
		first = FALSE;
		p = q;
	}
}

/* Plain words, folded at spaces. */
static void append_folded(GString *o, const char *s, int used)
{
	int col = used;
	gchar **w = g_strsplit(s, " ", -1);
	gboolean first = TRUE;
	for (int i = 0; w[i]; i++) {
		int l = strlen(w[i]);
		if (!first) {
			if (col + 1 + l > 78) {
				g_string_append(o, "\r\n ");
				col = 1;
			} else {
				g_string_append_c(o, ' ');
				col++;
			}
		}
		g_string_append(o, w[i]);
		col += l;
		first = FALSE;
	}
	g_strfreev(w);
}

char *encode_header_words(const char *s, int used)
{
	GString *o = g_string_new(NULL);
	char *clean = g_strdup(s ? s : "");
	for (char *c = clean; *c; c++)
		if (*c == '\r' || *c == '\n' || *c == '\t')
			*c = ' ';
	if (is_ascii(clean) && !strstr(clean, "=?"))
		append_folded(o, clean, used);
	else
		append_encoded(o, clean, used);
	g_free(clean);
	return g_string_free(o, FALSE);
}

static char *phrase_for(const char *name)
{
	if (!is_ascii(name))
		return NULL;    /* encoded words instead */
	if (strpbrk(name, ",;<>@:\"()[]\\.") || strstr(name, "=?"))
		return imap_quote(name);
	return g_strdup(name);
}

char *encode_address_list(GPtrArray *addrs, int used)
{
	GString *o = g_string_new(NULL);
	int col = used;
	for (guint i = 0; i < addrs->len; i++) {
		Addr *a = addrs->pdata[i];
		GString *one = g_string_new(NULL);
		if (a->name && *a->name) {
			char *ph = phrase_for(a->name);
			if (ph) {
				g_string_append(one, ph);
				g_free(ph);
			} else {
				append_encoded(one, a->name, col);
			}
			g_string_append_printf(one, " <%s>", a->addr);
		} else {
			g_string_append(one, a->addr);
		}
		const char *last_line = strrchr(one->str, '\n');
		int len = last_line ? (int)strlen(last_line + 1) : (int)one->len;
		if (i > 0) {
			g_string_append_c(o, ',');
			col++;
			if (col + 1 + len > 78 && !last_line) {
				g_string_append(o, "\r\n ");
				col = 1;
			} else {
				g_string_append_c(o, ' ');
				col++;
			}
		}
		g_string_append(o, one->str);
		col = last_line ? len : col + len;
		g_string_free(one, TRUE);
	}
	return g_string_free(o, FALSE);
}

/* Quoted-printable (RFC 2045), CRLF line ends, lines of at most 76. */
char *qp_encode(const char *s, gsize len)
{
	GString *o = g_string_sized_new(len + len / 8);
	int col = 0;
	const unsigned char *p = (const unsigned char *)s, *end = p + len;
	while (p < end) {
		unsigned char c = *p;
		if (c == '\r' && p + 1 < end && p[1] == '\n') {
			p++;
			continue;
		}
		if (c == '\n' || c == '\r') {
			g_string_append(o, "\r\n");
			col = 0;
			p++;
			continue;
		}
		gboolean at_eol = p + 1 >= end || p[1] == '\n' || p[1] == '\r';
		gboolean from = col == 0 && end - p >= 5 && !memcmp(p, "From ", 5);
		gboolean dot = col == 0 && c == '.';
		char buf[4];
		if (c == '=' || c >= 127 || (c < 32 && c != '\t') || ((c == ' ' || c == '\t') && at_eol) || from || dot)
			g_snprintf(buf, sizeof buf, "=%02X", c);
		else
			buf[0] = c, buf[1] = 0;
		int bl = strlen(buf);
		/* room for this and a soft break's "=" */
		if (col + bl > 75) {
			g_string_append(o, "=\r\n");
			col = 0;
		}
		g_string_append(o, buf);
		col += bl;
		p++;
	}
	return g_string_free(o, FALSE);
}

char *b64_encode_lines(const guchar *s, gsize len)
{
	char *all = g_base64_encode(s, len);
	gsize n = strlen(all);
	GString *o = g_string_sized_new(n + n / 38 + 4);
	for (gsize i = 0; i < n; i += 76) {
		g_string_append_len(o, all + i, MIN(76, n - i));
		g_string_append(o, "\r\n");
	}
	g_free(all);
	return g_string_free(o, FALSE);
}

char *new_message_id(const char *from_addr)
{
	char hex[33];
	random_hex(hex, 16);
	const char *at = from_addr ? strrchr(from_addr, '@') : NULL;
	const char *dom = at && at[1] && !strpbrk(at + 1, " <>\"") ? at + 1 : "g4linux.invalid";
	return g_strdup_printf("<%s@%s>", hex, dom);
}

/* text as lines ending CRLF */
static char *crlf(const char *s)
{
	GString *o = g_string_sized_new(strlen(s) + 64);
	for (const char *p = s; *p; p++) {
		if (*p == '\r')
			continue;
		if (*p == '\n')
			g_string_append(o, "\r\n");
		else
			g_string_append_c(o, *p);
	}
	if (o->len < 2 || strcmp(o->str + o->len - 2, "\r\n"))
		g_string_append(o, "\r\n");
	return g_string_free(o, FALSE);
}

static gboolean needs_qp(const char *s)
{
	int col = 0;
	for (const char *p = s; *p; p++) {
		if ((unsigned char)*p >= 0x80 || ((unsigned char)*p < 0x20 && *p != '\n' && *p != '\r' && *p != '\t'))
			return TRUE;
		if (*p == '\n') {
			col = 0;
			continue;
		}
		if (++col > 76)
			return TRUE;
		if (col == 1 && !strncmp(p, "From ", 5))
			return TRUE;
	}
	/* a line ending in white space would lose it on the way */
	return strstr(s, " \n") || strstr(s, "\t\n");
}

static void header_line(GString *o, const char *name, const char *value)
{
	g_string_append_printf(o, "%s: %s\r\n", name, value);
}

static gboolean add_list(GString *o, const char *name, const char *typed, GPtrArray *all, GError **err)
{
	if (!typed || !*g_strstrip(g_strdup(typed)))
		return TRUE;
	GPtrArray *list = addr_parse(typed);
	for (guint i = 0; i < list->len; i++) {
		Addr *a = list->pdata[i];
		if (!addr_valid(a->addr)) {
			g_set_error(err, MAIL_ERROR, MAIL_ERR_PROTO, "“%s” isn’t an email address.", a->addr);
			addr_list_free(list);
			return FALSE;
		}
	}
	if (list->len && o) {
		char *v = encode_address_list(list, strlen(name) + 2);
		header_line(o, name, v);
		g_free(v);
	}
	if (all)
		for (guint i = 0; i < list->len; i++)
			g_ptr_array_add(all, g_strdup(((Addr *)list->pdata[i])->addr));
	addr_list_free(list);
	return TRUE;
}

static char *param_filename(const char *pname, const char *name)
{
	if (is_ascii(name) && strlen(name) < 70 && !strpbrk(name, "\"\\\r\n")) {
		return g_strdup_printf("%s=\"%s\"", pname, name);
	}
	/* RFC 2231: name*=UTF-8''%E2%82%AC.pdf */
	GString *o = g_string_new(NULL);
	g_string_append_printf(o, "%s*=UTF-8''", pname);
	for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
		if (g_ascii_isalnum(*p) || strchr("!#$&+-.^_`|~", *p))
			g_string_append_c(o, *p);
		else
			g_string_append_printf(o, "%%%02X", *p);
	}
	return g_string_free(o, FALSE);
}

static gboolean add_attachment(GString *o, const char *boundary, Attach *a, GError **err)
{
	GBytes *data = a->data ? g_bytes_ref(a->data) : NULL;
	if (!data) {
		char *buf = NULL;
		gsize n = 0;
		if (!g_file_get_contents(a->path, &buf, &n, err))
			return FALSE;
		data = g_bytes_new_take(buf, n);
	}
	gsize n;
	const guchar *d = g_bytes_get_data(data, &n);
	char *name = a->name ? g_strdup(a->name) : a->path ? g_path_get_basename(a->path) : g_strdup("Attachment");
	char *type = a->type ? g_strdup(a->type) : NULL;
	if (!type) {
		char *ct = g_content_type_guess(name, d, MIN(n, 4096), NULL);
		type = g_content_type_get_mime_type(ct);
		g_free(ct);
		if (!type)
			type = g_strdup("application/octet-stream");
	}
	char *ctype_name;
	if (is_ascii(name)) {
		ctype_name = param_filename("name", name);
	} else {
		/* older mailers read only this */
		char *enc = encode_header_words(name, 0);
		g_strdelimit(enc, "\r\n", ' ');
		ctype_name = g_strdup_printf("name=\"%s\"", enc);
		g_free(enc);
	}
	char *disp_name = param_filename("filename", name);
	g_string_append_printf(o, "--%s\r\nContent-Type: %s;\r\n %s\r\nContent-Disposition: attachment;\r\n %s\r\n"
			       "Content-Transfer-Encoding: base64\r\n\r\n", boundary, type, ctype_name, disp_name);
	char *b = b64_encode_lines(d, n);
	g_string_append(o, b);
	g_free(b);
	g_free(ctype_name);
	g_free(disp_name);
	g_free(name);
	g_free(type);
	g_bytes_unref(data);
	return TRUE;
}

GBytes *build_message(Outgoing *m, GError **err)
{
	GString *o = g_string_new(NULL);
	char *date = rfc5322_date(g_get_real_time() / G_USEC_PER_SEC);
	header_line(o, "Date", date);
	g_free(date);

	GPtrArray *from = g_ptr_array_new_with_free_func((GDestroyNotify)addr_free);
	Addr *fa = g_new0(Addr, 1);
	fa->name = g_strdup(m->from_name);
	fa->addr = g_strdup(m->from_addr);
	g_ptr_array_add(from, fa);
	char *fv = encode_address_list(from, 6);
	header_line(o, "From", fv);
	g_free(fv);
	addr_list_free(from);

	if (!add_list(o, "To", m->to, NULL, err) || !add_list(o, "Cc", m->cc, NULL, err) ||
	    !add_list(m->include_bcc ? o : NULL, "Bcc", m->bcc, NULL, err)) {
		g_string_free(o, TRUE);
		return NULL;
	}
	char *subj = encode_header_words(m->subject && *m->subject ? m->subject : "", 9);
	header_line(o, "Subject", subj);
	g_free(subj);
	if (!m->msgid)
		m->msgid = new_message_id(m->from_addr);
	header_line(o, "Message-ID", m->msgid);
	if (m->in_reply_to && *m->in_reply_to)
		header_line(o, "In-Reply-To", m->in_reply_to);
	if (m->references && *m->references) {
		char *sq = str_squash(m->references);
		GString *f = g_string_new(NULL);
		append_folded(f, sq, 12);
		header_line(o, "References", f->str);
		g_string_free(f, TRUE);
		g_free(sq);
	}
	header_line(o, "MIME-Version", "1.0");

	char *body = crlf(m->body ? m->body : "");
	gboolean qp = needs_qp(body);
	char *text = qp ? qp_encode(body, strlen(body)) : g_strdup(body);
	const char *te = qp ? "quoted-printable" : "7bit";
	if (!m->attachments || !m->attachments->len) {
		g_string_append_printf(o, "Content-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: %s\r\n\r\n", te);
		g_string_append(o, text);
	} else {
		char hex[25], boundary[48];
		random_hex(hex, 12);
		g_snprintf(boundary, sizeof boundary, "=_g4mail_%s", hex);
		g_string_append_printf(o, "Content-Type: multipart/mixed;\r\n boundary=\"%s\"\r\n\r\n", boundary);
		g_string_append_printf(o, "--%s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: %s\r\n\r\n",
				       boundary, te);
		g_string_append(o, text);
		/* the line break before a boundary belongs to the boundary, not the text */
		g_string_append(o, "\r\n");
		for (guint i = 0; i < m->attachments->len; i++)
			if (!add_attachment(o, boundary, m->attachments->pdata[i], err)) {
				g_free(body);
				g_free(text);
				g_string_free(o, TRUE);
				return NULL;
			}
		g_string_append_printf(o, "--%s--\r\n", boundary);
	}
	g_free(body);
	g_free(text);
	return g_string_free_to_bytes(o);
}
