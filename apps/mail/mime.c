/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Reading messages: the MIME tree, transfer encodings (base64, quoted-printable,
 * uuencode), character sets, RFC 2047 encoded words in headers, RFC 2231 parameters
 * (long and non-ASCII file names), address lists, format=flowed, and HTML turned into
 * readable text.
 *
 * Mail is from strangers: everything here expects to be lied to. Nothing is read
 * past the end of the message, nesting is limited, every byte is handled as an
 * unsigned char (never cast to wider types), and whatever comes out is valid UTF-8.
 * No structure is ever overlaid on the bytes, so byte order never matters. */
#include "mail.h"

#define MAX_DEPTH 24
#define MAX_PARTS 800

/* ---- Headers ---- */

/* Is the line at p (len bytes) the header "name:"? */
static gboolean line_is(const char *p, const char *end, const char *name, gsize nlen)
{
	return (gsize)(end - p) > nlen && p[nlen] == ':' && !g_ascii_strncasecmp(p, name, nlen);
}

char *mime_header(const char *head, gsize len, const char *name)
{
	if (!head)
		return NULL;
	const char *end = head + len, *p = head;
	gsize nlen = strlen(name);
	while (p < end) {
		const char *eol = memchr(p, '\n', end - p);
		if (!eol)
			eol = end;
		if (line_is(p, eol, name, nlen)) {
			GString *v = g_string_new(NULL);
			const char *q = p + nlen + 1;
			for (;;) {
				const char *e = eol;
				if (e > q && e[-1] == '\r')
					e--;
				g_string_append_len(v, q, e - q);
				if (eol >= end || eol + 1 >= end || (eol[1] != ' ' && eol[1] != '\t'))
					break;
				/* a folded line: the line break goes, the space stays */
				q = eol + 1;
				eol = memchr(q, '\n', end - q);
				if (!eol)
					eol = end;
			}
			char *s = g_string_free(v, FALSE);
			/* tabs from folding as plain spaces */
			for (char *c = s; *c; c++)
				if (*c == '\t')
					*c = ' ';
			return g_strstrip(s);
		}
		p = eol + 1;
	}
	return NULL;
}

char *mime_header_decoded(const char *head, gsize len, const char *name)
{
	char *raw = mime_header(head, len, name);
	if (!raw)
		return NULL;
	char *d = rfc2047_decode(raw);
	g_free(raw);
	return d;
}

/* ---- Character sets ---- */

static const char *charset_alias(const char *cs)
{
	static const struct { const char *from, *to; } A[] = {
		{"utf8", "UTF-8"}, {"utf-8", "UTF-8"}, {"unicode-1-1-utf-8", "UTF-8"},
		{"us-ascii", "UTF-8"}, {"ascii", "UTF-8"}, {"ansi_x3.4-1968", "UTF-8"}, {"646", "UTF-8"},
		/* What the web learned: these labels mean the larger Windows sets. */
		{"iso-8859-1", "WINDOWS-1252"}, {"iso8859-1", "WINDOWS-1252"}, {"latin1", "WINDOWS-1252"},
		{"latin-1", "WINDOWS-1252"}, {"l1", "WINDOWS-1252"}, {"cp819", "WINDOWS-1252"},
		{"iso-8859-9", "WINDOWS-1254"}, {"iso-8859-11", "WINDOWS-874"}, {"tis-620", "WINDOWS-874"},
		{"gb2312", "GB18030"}, {"gbk", "GB18030"}, {"x-gbk", "GB18030"}, {"cp936", "GB18030"}, {"euc-cn", "GB18030"},
		{"ks_c_5601-1987", "CP949"}, {"ks_c_5601", "CP949"}, {"euc-kr", "CP949"}, {"korean", "CP949"},
		{"shift_jis", "CP932"}, {"shift-jis", "CP932"}, {"sjis", "CP932"}, {"x-sjis", "CP932"}, {"ms_kanji", "CP932"},
		{"iso-2022-jp", "ISO-2022-JP-2"}, {"csiso2022jp", "ISO-2022-JP-2"},
		{"big5", "BIG5-HKSCS"}, {"x-x-big5", "BIG5-HKSCS"},
		{"macintosh", "MACINTOSH"}, {"x-mac-roman", "MACINTOSH"}, {"mac", "MACINTOSH"},
		{"utf-7", "UTF-7"}, {"unicode-1-1-utf-7", "UTF-7"},
		{"x-user-defined", "WINDOWS-1252"}, {"unknown-8bit", NULL}, {"x-unknown", NULL}, {"unknown", NULL},
		{"default", NULL}, {"charset", NULL},
	};
	for (gsize i = 0; i < G_N_ELEMENTS(A); i++)
		if (!g_ascii_strcasecmp(cs, A[i].from))
			return A[i].to ? A[i].to : "";
	return cs;
}

/* The bytes as UTF-8, however they're labelled: a label we can't use, or bytes that
 * aren't what the label says, fall back to UTF-8 if they're valid UTF-8, and then to
 * Windows-1252, which has a character for nearly every byte. Always valid UTF-8. */
char *charset_to_utf8(const char *bytes, gssize len, const char *charset)
{
	if (!bytes)
		return g_strdup("");
	if (len < 0)
		len = strlen(bytes);
	char *cs = charset ? g_strstrip(g_strdup(charset)) : g_strdup("");
	/* 'charset="utf-8"' sometimes keeps its quotes; "utf-8*en" its language */
	g_strdelimit(cs, "\"'", ' ');
	g_strstrip(cs);
	char *star = strchr(cs, '*');
	if (star)
		*star = 0;
	const char *use = *cs ? charset_alias(cs) : "";
	char *out = NULL;
	/* UTF-16 and UTF-32 with no byte-order mark are big-endian (RFC 2781), whatever
	 * this processor is; iconv would otherwise guess differently on x86 and PowerPC. */
	const unsigned char *u = (const unsigned char *)bytes;
	if (!g_ascii_strcasecmp(use, "utf-16") || !g_ascii_strcasecmp(use, "utf16") || !g_ascii_strcasecmp(use, "ucs-2")) {
		if (len >= 2 && u[0] == 0xff && u[1] == 0xfe)
			use = "UTF-16LE", bytes += 2, len -= 2;
		else if (len >= 2 && u[0] == 0xfe && u[1] == 0xff)
			use = "UTF-16BE", bytes += 2, len -= 2;
		else
			use = "UTF-16BE";
	} else if (!g_ascii_strcasecmp(use, "utf-32") || !g_ascii_strcasecmp(use, "ucs-4")) {
		if (len >= 4 && u[0] == 0xff && u[1] == 0xfe && !u[2] && !u[3])
			use = "UTF-32LE", bytes += 4, len -= 4;
		else if (len >= 4 && !u[0] && !u[1] && u[2] == 0xfe && u[3] == 0xff)
			use = "UTF-32BE", bytes += 4, len -= 4;
		else
			use = "UTF-32BE";
	}
	if (!*use || !g_ascii_strcasecmp(use, "UTF-8")) {
		if (g_utf8_validate(bytes, len, NULL) && !memchr(bytes, 0, len))
			out = g_strndup(bytes, len);
	} else {
		gsize got = 0;
		GError *e = NULL;
		out = g_convert(bytes, len, "UTF-8", use, NULL, &got, &e);
		if (e) {
			g_clear_pointer(&out, g_free);
			g_error_free(e);
		}
		if (out && !g_utf8_validate(out, got, NULL))
			g_clear_pointer(&out, g_free);
	}
	if (!out && g_utf8_validate(bytes, len, NULL))
		out = g_strndup(bytes, len);
	if (!out)
		out = g_convert_with_fallback(bytes, len, "UTF-8", "WINDOWS-1252", "?", NULL, NULL, NULL);
	if (!out)
		out = g_convert_with_fallback(bytes, len, "UTF-8", "ISO-8859-1", "?", NULL, NULL, NULL);
	if (!out)
		out = g_utf8_make_valid(bytes, len);
	g_free(cs);
	return out;
}

/* ---- Transfer encodings ---- */

static int hexval(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

/* Quoted-printable: "=XX" a byte, "=" at the end of a line a soft break; anything
 * malformed is kept as it was. In a header (Q encoding) "_" is a space. */
GBytes *qp_decode(const char *s, gsize len, gboolean header)
{
	GByteArray *o = g_byte_array_sized_new(len);
	const unsigned char *p = (const unsigned char *)s, *end = p + len;
	while (p < end) {
		unsigned char c = *p;
		if (c == '=') {
			int h1 = p + 1 < end ? hexval(p[1]) : -1, h2 = p + 2 < end ? hexval(p[2]) : -1;
			if (h1 >= 0 && h2 >= 0) {
				guint8 b = (guint8)(h1 * 16 + h2);
				g_byte_array_append(o, &b, 1);
				p += 3;
				continue;
			}
			/* a soft line break, perhaps after spaces someone's mailer left */
			const unsigned char *q = p + 1;
			while (q < end && (*q == ' ' || *q == '\t'))
				q++;
			if (q < end && *q == '\r')
				q++;
			if (q < end && *q == '\n') {
				p = q + 1;
				continue;
			}
			if (q >= end) {
				p = q;
				continue;
			}
		} else if (c == '_' && header) {
			c = ' ';
		}
		g_byte_array_append(o, &c, 1);
		p++;
	}
	return g_byte_array_free_to_bytes(o);
}

GBytes *b64_decode(const char *s, gsize len)
{
	/* Anything outside the alphabet (line breaks, spaces, junk) is stepped over;
	 * missing padding is fine; "=" ends a block, so blocks glued together (each
	 * padded) still decode. */
	static signed char val[256];
	static gsize once;
	if (g_once_init_enter(&once)) {
		memset(val, -1, sizeof val);
		const char *A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		for (int i = 0; i < 64; i++)
			val[(unsigned char)A[i]] = (signed char)i;
		val['-'] = 62;    /* the URL-safe alphabet, which some mailers use */
		val['_'] = 63;
		g_once_init_leave(&once, 1);
	}
	GByteArray *o = g_byte_array_sized_new(len * 3 / 4 + 4);
	guint32 bits = 0;
	int nbits = 0;
	for (gsize i = 0; i < len; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == '=') {
			bits = 0;
			nbits = 0;
			continue;
		}
		if (val[c] < 0)
			continue;
		bits = (bits << 6) | (guint32)val[c];
		nbits += 6;
		if (nbits >= 8) {
			nbits -= 8;
			guint8 byte = (guint8)((bits >> nbits) & 0xff);
			g_byte_array_append(o, &byte, 1);
		}
	}
	return g_byte_array_free_to_bytes(o);
}

GBytes *uu_decode(const char *s, gsize len)
{
	GByteArray *o = g_byte_array_new();
	const char *p = s, *end = s + len;
	gboolean in = FALSE;
	while (p < end) {
		const char *eol = memchr(p, '\n', end - p);
		if (!eol)
			eol = end;
		gsize ll = eol - p;
		if (ll && p[ll - 1] == '\r')
			ll--;
		if (!in) {
			if (ll >= 6 && !strncmp(p, "begin ", 6))
				in = TRUE;
		} else if (ll >= 3 && !strncmp(p, "end", 3)) {
			break;
		} else if (ll > 0) {
			int n = (p[0] - 32) & 63;
			const unsigned char *q = (const unsigned char *)p + 1;
			const unsigned char *qe = (const unsigned char *)p + ll;
			while (n > 0 && q < qe) {
				unsigned char c[4] = {0, 0, 0, 0};
				for (int i = 0; i < 4; i++)
					c[i] = q + i < qe ? (q[i] - 32) & 63 : 0;
				guint8 b[3] = {(guint8)(c[0] << 2 | c[1] >> 4), (guint8)(c[1] << 4 | c[2] >> 2), (guint8)(c[2] << 6 | c[3])};
				g_byte_array_append(o, b, MIN(n, 3));
				n -= 3;
				q += 4;
			}
		}
		p = eol + 1;
	}
	return g_byte_array_free_to_bytes(o);
}

/* ---- RFC 2047 ---- */

/* An encoded word at p: =?charset?B|Q?text?=. Sets where it ends. */
static gboolean encoded_word(const char *p, const char *end, char **charset, char *enc, const char **text,
			     gsize *tlen, const char **after)
{
	if (end - p < 8 || p[0] != '=' || p[1] != '?')
		return FALSE;
	const char *cs = p + 2, *q = cs;
	while (q < end && *q != '?' && *q != ' ' && q - cs < 64)
		q++;
	if (q + 3 >= end || *q != '?' || q == cs)
		return FALSE;
	char e = g_ascii_toupper(q[1]);
	if ((e != 'B' && e != 'Q') || q[2] != '?')
		return FALSE;
	const char *t = q + 3, *te = t;
	/* the text runs to "?="; spaces aren't allowed inside, but some mailers put them in */
	while (te + 1 < end && !(te[0] == '?' && te[1] == '='))
		te++;
	if (te + 1 >= end)
		return FALSE;
	*charset = g_strndup(cs, q - cs);
	*enc = e;
	*text = t;
	*tlen = te - t;
	*after = te + 2;
	return TRUE;
}

char *rfc2047_decode(const char *in)
{
	if (!in)
		return g_strdup("");
	/* Raw 8-bit text outside encoded words: UTF-8 if it is, else Windows-1252. */
	char *src = g_utf8_validate(in, -1, NULL) ? g_strdup(in) : charset_to_utf8(in, -1, "windows-1252");
	GString *out = g_string_new(NULL);
	GByteArray *pend = g_byte_array_new();
	char *pend_cs = NULL;
	GString *ws = g_string_new(NULL);
	gboolean last_enc = FALSE;
	const char *p = src, *end = src + strlen(src);

#define FLUSH_PENDING() do { \
		if (pend->len) { \
			char *t_ = charset_to_utf8((const char *)pend->data, pend->len, pend_cs); \
			g_string_append(out, t_); \
			g_free(t_); \
			g_byte_array_set_size(pend, 0); \
		} \
		g_clear_pointer(&pend_cs, g_free); \
	} while (0)

	while (p < end) {
		char *cs = NULL, e = 0;
		const char *t = NULL, *after = NULL;
		gsize tl = 0;
		if (*p == '=' && encoded_word(p, end, &cs, &e, &t, &tl, &after)) {
			GBytes *b = e == 'B' ? b64_decode(t, tl) : qp_decode(t, tl, TRUE);
			if (!last_enc) {
				FLUSH_PENDING();
				g_string_append(out, ws->str);
			}
			g_string_truncate(ws, 0);
			char *lang = strchr(cs, '*');
			if (lang)
				*lang = 0;
			if (pend_cs && g_ascii_strcasecmp(pend_cs, cs))
				FLUSH_PENDING();
			if (!pend_cs)
				pend_cs = g_strdup(cs);
			gsize bl;
			const guint8 *bd = g_bytes_get_data(b, &bl);
			g_byte_array_append(pend, bd, bl);
			g_bytes_unref(b);
			g_free(cs);
			last_enc = TRUE;
			p = after;
			continue;
		}
		if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
			if (last_enc)
				g_string_append_c(ws, *p == '\t' ? ' ' : *p);
			else
				g_string_append_c(out, *p == '\t' ? ' ' : *p);
			p++;
			continue;
		}
		FLUSH_PENDING();
		g_string_append(out, ws->str);
		g_string_truncate(ws, 0);
		g_string_append_c(out, *p++);
		last_enc = FALSE;
	}
	FLUSH_PENDING();
	g_string_append(out, ws->str);
#undef FLUSH_PENDING
	g_byte_array_unref(pend);
	g_string_free(ws, TRUE);
	g_free(src);
	/* no line breaks or controls left in a header for people to see */
	for (gsize i = 0; i < out->len; i++)
		if ((unsigned char)out->str[i] < 0x20)
			out->str[i] = ' ';
	char *r = g_string_free(out, FALSE);
	if (!g_utf8_validate(r, -1, NULL)) {
		char *v = g_utf8_make_valid(r, -1);
		g_free(r);
		r = v;
	}
	return r;
}

/* ---- Content-Type and its parameters ---- */

typedef struct {
	int index;
	gboolean encoded;
	char *value;
} Seg;

static void seg_free(gpointer p)
{
	Seg *s = p;
	g_free(s->value);
	g_free(s);
}

static int seg_cmp(gconstpointer a, gconstpointer b)
{
	const Seg *x = *(Seg *const *)a, *y = *(Seg *const *)b;
	return x->index - y->index;
}

static const char *skip_cfws(const char *p)
{
	for (;;) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			p++;
		if (*p != '(')
			return p;
		int depth = 0;
		do {
			if (*p == '\\' && p[1])
				p++;
			else if (*p == '(')
				depth++;
			else if (*p == ')')
				depth--;
			p++;
		} while (*p && depth > 0);
	}
}

/* A token or quoted string at *pp; moves past it. A parameter's value (spaces_ok)
 * may be unquoted words with spaces in, as some mailers write file names. */
static char *read_value(const char **pp, const char *stops, gboolean spaces_ok)
{
	const char *p = skip_cfws(*pp);
	GString *v = g_string_new(NULL);
	if (*p == '"') {
		p++;
		while (*p && *p != '"') {
			if (*p == '\\' && p[1])
				p++;
			g_string_append_c(v, *p++);
		}
		if (*p == '"')
			p++;
	} else {
		while (*p && !strchr(stops, *p) && *p != ' ' && *p != '\t')
			g_string_append_c(v, *p++);
		/* unquoted values with spaces (filename=My File.pdf) — keep reading to the ';' */
		const char *q = p;
		while (*q == ' ' || *q == '\t')
			q++;
		if (spaces_ok && *q && !strchr(stops, *q) && *q != '(') {
			while (*p && *p != ';') {
				g_string_append_c(v, *p++);
			}
			while (v->len && (v->str[v->len - 1] == ' ' || v->str[v->len - 1] == '\t'))
				g_string_truncate(v, v->len - 1);
		}
	}
	*pp = p;
	return g_string_free(v, FALSE);
}

static char *pct_decode(const char *s, gsize *len)
{
	GString *o = g_string_new(NULL);
	for (const char *p = s; *p; p++) {
		int a, b;
		if (*p == '%' && (a = hexval(p[1])) >= 0 && (b = hexval(p[2])) >= 0) {
			g_string_append_c(o, (char)(a * 16 + b));
			p += 2;
		} else {
			g_string_append_c(o, *p);
		}
	}
	*len = o->len;
	return g_string_free(o, FALSE);
}

/* "text/plain; charset=utf-8; name*0*=UTF-8''%E2%82%AC; name*1=.txt" -> "text/plain",
 * with the parameters joined, decoded and in UTF-8. */
static char *parse_params(const char *s, GHashTable *params)
{
	const char *p = skip_cfws(s ? s : "");
	char *main = read_value(&p, ";", FALSE);
	g_strstrip(main);
	GHashTable *segs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
	while (*p) {
		while (*p && *p != ';')
			p++;
		if (*p != ';')
			break;
		p = skip_cfws(p + 1);
		const char *ns = p;
		while (*p && *p != '=' && *p != ';' && *p != ' ' && *p != '\t')
			p++;
		char *name = g_ascii_strdown(ns, p - ns);
		p = skip_cfws(p);
		if (*p != '=') {
			g_free(name);
			continue;
		}
		p++;
		char *val = read_value(&p, ";", TRUE);
		/* name*N*, name*N, name* */
		char *star = strchr(name, '*');
		if (!star) {
			if (!g_hash_table_contains(params, name)) {
				char *dec = strstr(val, "=?") ? rfc2047_decode(val) : charset_to_utf8(val, -1, NULL);
				g_hash_table_insert(params, g_strdup(name), dec);
			}
		} else {
			Seg *sg = g_new0(Seg, 1);
			sg->encoded = name[strlen(name) - 1] == '*';
			sg->index = g_ascii_isdigit(star[1]) ? atoi(star + 1) : 0;
			sg->value = g_strdup(val);
			*star = 0;
			GPtrArray *list = g_hash_table_lookup(segs, name);
			if (!list) {
				list = g_ptr_array_new_with_free_func(seg_free);
				g_hash_table_insert(segs, g_strdup(name), list);
			}
			if (list->len < 100)
				g_ptr_array_add(list, sg);
			else
				seg_free(sg);
		}
		g_free(name);
		g_free(val);
	}
	/* RFC 2231's pieces win over a plain parameter of the same name */
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, segs);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		GPtrArray *list = v;
		g_ptr_array_sort(list, seg_cmp);
		GString *bytes = g_string_new(NULL);
		char *cs = NULL;
		for (guint i = 0; i < list->len; i++) {
			Seg *sg = list->pdata[i];
			const char *val = sg->value;
			if (sg->encoded && i == 0) {
				/* charset'language'%XX... */
				const char *q1 = strchr(val, '\'');
				const char *q2 = q1 ? strchr(q1 + 1, '\'') : NULL;
				if (q1 && q2) {
					cs = g_strndup(val, q1 - val);
					val = q2 + 1;
				}
			}
			if (sg->encoded) {
				gsize n;
				char *d = pct_decode(val, &n);
				g_string_append_len(bytes, d, n);
				g_free(d);
			} else {
				g_string_append(bytes, val);
			}
		}
		char *text = charset_to_utf8(bytes->str, bytes->len, cs && *cs ? cs : NULL);
		g_hash_table_insert(params, g_strdup(k), text);
		g_string_free(bytes, TRUE);
		g_free(cs);
	}
	g_hash_table_unref(segs);
	return main;
}

/* ---- The tree ---- */

typedef struct {
	int parts;
} Ctx;

static void part_free(Part *p)
{
	if (!p)
		return;
	if (p->kids) {
		for (guint i = 0; i < p->kids->len; i++)
			part_free(p->kids->pdata[i]);
		g_ptr_array_free(p->kids, TRUE);
	}
	if (p->params)
		g_hash_table_unref(p->params);
	g_free(p->type);
	g_free(p->subtype);
	g_free(p->disposition);
	g_free(p->filename);
	g_free(p->cid);
	g_free(p->encoding);
	g_free(p);
}

/* Where the header block ends and the body begins. */
static void split_head(const char *d, gsize len, gsize *head_len, gsize *body_off)
{
	/* No headers at all: the part starts with its blank line, or its first line
	 * isn't a header ("Name: value"). */
	if (len == 0 || d[0] == '\n' || (len > 1 && d[0] == '\r' && d[1] == '\n')) {
		*head_len = 0;
		*body_off = d[0] == '\n' ? 1 : len > 1 ? 2 : len;
		return;
	}
	const char *colon = NULL;
	for (gsize i = 0; i < len && i < 200; i++) {
		if (d[i] == ':') {
			colon = d + i;
			break;
		}
		if (d[i] == ' ' || d[i] == '\t' || d[i] == '\n')
			break;
	}
	if (!colon) {
		*head_len = 0;
		*body_off = 0;
		return;
	}
	for (gsize i = 0; i + 1 < len; i++) {
		if (d[i] != '\n')
			continue;
		if (d[i + 1] == '\n') {
			*head_len = i + 1;
			*body_off = i + 2;
			return;
		}
		if (d[i + 1] == '\r' && i + 2 < len && d[i + 2] == '\n') {
			*head_len = i + 1;
			*body_off = i + 3;
			return;
		}
	}
	*head_len = len;
	*body_off = len;
}

static Part *parse_part(const char *d, gsize len, Part *parent, int depth, gboolean digest, Ctx *ctx);

static void split_multipart(Part *p, const char *boundary, Ctx *ctx)
{
	gsize bl = strlen(boundary);
	const char *d = p->body, *end = p->body + p->body_len;
	const char *start = NULL;     /* where the current part's content began */
	const char *line = d;
	gboolean digest = !strcmp(p->subtype, "digest");
	while (line < end) {
		const char *eol = memchr(line, '\n', end - line);
		const char *next = eol ? eol + 1 : end;
		if ((gsize)(end - line) >= 2 + bl && line[0] == '-' && line[1] == '-' && !memcmp(line + 2, boundary, bl)) {
			const char *after = line + 2 + bl;
			gboolean close = after + 1 < end && after[0] == '-' && after[1] == '-';
			/* only white space may follow the boundary on its line */
			const char *q = close ? after + 2 : after;
			while (q < end && (*q == ' ' || *q == '\t' || *q == '\r'))
				q++;
			if (q >= end || *q == '\n') {
				if (start) {
					/* the line break before the boundary belongs to the boundary */
					const char *pe = line;
					if (pe > start && pe[-1] == '\n')
						pe--;
					if (pe > start && pe[-1] == '\r')
						pe--;
					if (ctx->parts < MAX_PARTS)
						g_ptr_array_add(p->kids, parse_part(start, pe - start, p, p->depth + 1, digest, ctx));
				}
				if (close)
					return;
				start = next;
			}
		}
		line = next;
	}
	/* no closing boundary: the last part runs to the end */
	if (start && start < end && ctx->parts < MAX_PARTS)
		g_ptr_array_add(p->kids, parse_part(start, end - start, p, p->depth + 1, digest, ctx));
}

static Part *parse_part(const char *d, gsize len, Part *parent, int depth, gboolean digest, Ctx *ctx)
{
	ctx->parts++;
	Part *p = g_new0(Part, 1);
	p->parent = parent;
	p->depth = depth;
	p->params = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	gsize hl, bo;
	split_head(d, len, &hl, &bo);
	p->head = d;
	p->head_len = hl;
	p->body = d + bo;
	p->body_len = len - bo;

	char *ct = mime_header(d, hl, "Content-Type");
	char *main = parse_params(ct ? ct : (digest ? "message/rfc822" : "text/plain"), p->params);
	char *slash = strchr(main, '/');
	if (slash && slash != main && slash[1]) {
		p->type = g_ascii_strdown(main, slash - main);
		p->subtype = g_ascii_strdown(slash + 1, -1);
		g_strstrip(p->subtype);
	} else if (!g_ascii_strcasecmp(main, "text") || !*main) {
		p->type = g_strdup("text");
		p->subtype = g_strdup("plain");
	} else {
		/* a type with no subtype: treat it as data */
		p->type = g_strdup("application");
		p->subtype = g_strdup("octet-stream");
	}
	g_free(main);
	g_free(ct);

	char *cd = mime_header(d, hl, "Content-Disposition");
	if (cd) {
		GHashTable *dp = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
		char *disp = parse_params(cd, dp);
		p->disposition = g_ascii_strdown(disp, -1);
		const char *fn = g_hash_table_lookup(dp, "filename");
		if (fn && *fn)
			p->filename = g_strdup(fn);
		g_free(disp);
		g_hash_table_unref(dp);
		g_free(cd);
	}
	if (!p->filename) {
		const char *n = g_hash_table_lookup(p->params, "name");
		if (n && *n)
			p->filename = g_strdup(n);
	}
	if (p->filename) {
		/* only the last part of a path, and nothing that could be a hidden file or a control */
		char *base = g_path_get_basename(p->filename);
		char *b2 = strrchr(base, '\\') ? g_strdup(strrchr(base, '\\') + 1) : g_strdup(base);
		g_free(base);
		for (char *c = b2; *c; c++)
			if ((unsigned char)*c < 0x20 || *c == '/')
				*c = '_';
		while (b2[0] == '.')
			memmove(b2, b2 + 1, strlen(b2));
		g_free(p->filename);
		p->filename = *b2 ? b2 : (g_free(b2), NULL);
	}
	char *cid = mime_header(d, hl, "Content-ID");
	if (cid) {
		char *s = cid;
		while (*s == '<' || *s == ' ')
			s++;
		char *e = s + strlen(s);
		while (e > s && (e[-1] == '>' || e[-1] == ' '))
			e--;
		p->cid = g_strndup(s, e - s);
		g_free(cid);
	}
	char *cte = mime_header(d, hl, "Content-Transfer-Encoding");
	if (cte) {
		char *tok = cte;
		while (*tok == ' ' || *tok == '"')
			tok++;
		char *e = tok;
		while (*e && *e != ' ' && *e != ';' && *e != '"' && *e != '(')
			e++;
		p->encoding = g_ascii_strdown(tok, e - tok);
		g_free(cte);
	} else {
		p->encoding = g_strdup("7bit");
	}

	if (!strcmp(p->type, "multipart")) {
		p->kids = g_ptr_array_new();
		const char *b = g_hash_table_lookup(p->params, "boundary");
		if (b && *b && strlen(b) <= 200 && depth < MAX_DEPTH)
			split_multipart(p, b, ctx);
		if (!p->kids->len) {
			/* a multipart with no parts we can find: show its body as text */
			g_free(p->type);
			g_free(p->subtype);
			p->type = g_strdup("text");
			p->subtype = g_strdup("plain");
		}
	} else if (!strcmp(p->type, "message") && (!strcmp(p->subtype, "rfc822") || !strcmp(p->subtype, "global")) &&
		   depth < MAX_DEPTH && p->body_len) {
		p->kids = g_ptr_array_new();
		/* (a message inside should be 7bit, 8bit or binary; if someone encoded it, decode it first —
		 * but its bytes must live as long as ours, so such a message is kept as an attachment only) */
		if (!g_strcmp0(p->encoding, "7bit") || !g_strcmp0(p->encoding, "8bit") || !g_strcmp0(p->encoding, "binary"))
			g_ptr_array_add(p->kids, parse_part(p->body, p->body_len, p, depth + 1, FALSE, ctx));
	}
	return p;
}

Message *mime_parse(GBytes *raw)
{
	Message *m = g_new0(Message, 1);
	m->raw = g_bytes_ref(raw);
	gsize len;
	const char *d = g_bytes_get_data(raw, &len);
	if (!d) {
		d = "";
		len = 0;
	}
	Ctx ctx = {0};
	m->root = parse_part(d, len, NULL, 0, FALSE, &ctx);
	const char *h = m->root->head;
	gsize hl = m->root->head_len;
	m->subject = mime_header_decoded(h, hl, "Subject");
	m->from = mime_header_decoded(h, hl, "From");
	m->to = mime_header_decoded(h, hl, "To");
	m->cc = mime_header_decoded(h, hl, "Cc");
	m->reply_to = mime_header_decoded(h, hl, "Reply-To");
	m->date_s = mime_header(h, hl, "Date");
	m->msgid = mime_header(h, hl, "Message-ID");
	m->in_reply_to = mime_header(h, hl, "In-Reply-To");
	m->refs = mime_header(h, hl, "References");
	m->date = parse_rfc5322_date(m->date_s);
	return m;
}

void mime_free(Message *m)
{
	if (!m)
		return;
	part_free(m->root);
	g_bytes_unref(m->raw);
	g_free(m->subject);
	g_free(m->from);
	g_free(m->to);
	g_free(m->cc);
	g_free(m->reply_to);
	g_free(m->date_s);
	g_free(m->msgid);
	g_free(m->in_reply_to);
	g_free(m->refs);
	g_free(m);
}

const char *mime_param(const Part *p, const char *name)
{
	return p && p->params ? g_hash_table_lookup(p->params, name) : NULL;
}

GBytes *mime_decode_body(const Part *p)
{
	const char *e = p->encoding ? p->encoding : "7bit";
	if (!strcmp(e, "base64") || !strcmp(e, "x-base64"))
		return b64_decode(p->body, p->body_len);
	if (!strcmp(e, "quoted-printable") || !strcmp(e, "x-quoted-printable") || !strcmp(e, "qp"))
		return qp_decode(p->body, p->body_len, FALSE);
	if (!strcmp(e, "x-uuencode") || !strcmp(e, "uuencode") || !strcmp(e, "x-uue") || !strcmp(e, "uue"))
		return uu_decode(p->body, p->body_len);
	return g_bytes_new(p->body, p->body_len);
}

/* An HTML part with no charset parameter may say it in a <meta>. */
static char *html_meta_charset(const char *d, gsize n)
{
	gsize lim = MIN(n, 4096);
	char *low = g_ascii_strdown(d, lim);
	char *r = NULL;
	char *m = strstr(low, "charset=");
	if (m) {
		m += 8;
		while (*m == '"' || *m == '\'' || *m == ' ')
			m++;
		char *e = m;
		while (*e && (g_ascii_isalnum(*e) || *e == '-' || *e == '_' || *e == ':' || *e == '.'))
			e++;
		if (e > m && e - m < 40)
			r = g_strndup(m, e - m);
	}
	g_free(low);
	return r;
}

char *mime_part_text(const Part *p)
{
	GBytes *b = mime_decode_body(p);
	gsize n;
	const char *d = g_bytes_get_data(b, &n);
	if (!d)
		d = "";
	const char *cs = mime_param(p, "charset");
	char *meta = NULL;
	if ((!cs || !*cs) && !g_strcmp0(p->subtype, "html"))
		cs = meta = html_meta_charset(d, n);
	char *t = charset_to_utf8(d, n, cs);
	g_free(meta);
	g_bytes_unref(b);
	/* one kind of line break, and no NULs */
	GString *o = g_string_sized_new(strlen(t));
	for (const char *c = t; *c; c++) {
		if (*c == '\r') {
			if (c[1] != '\n')
				g_string_append_c(o, '\n');
			continue;
		}
		g_string_append_c(o, *c);
	}
	g_free(t);
	char *out = g_string_free(o, FALSE);
	if (!g_strcmp0(p->subtype, "plain")) {
		const char *fmt = mime_param(p, "format");
		if (fmt && !g_ascii_strcasecmp(fmt, "flowed")) {
			const char *ds = mime_param(p, "delsp");
			char *f = flowed_to_text(out, ds && !g_ascii_strcasecmp(ds, "yes"));
			g_free(out);
			out = f;
		}
	}
	return out;
}

static gboolean is_text_body(const Part *p)
{
	return !strcmp(p->type, "text") && (!strcmp(p->subtype, "plain") || !strcmp(p->subtype, "html") ||
					    !strcmp(p->subtype, "enriched") || !strcmp(p->subtype, "rfc822-headers"));
}

gboolean mime_is_attachment(const Part *p)
{
	if (p->kids && p->kids->len && strcmp(p->type, "message"))
		return FALSE;
	if (p->disposition && !strcmp(p->disposition, "attachment"))
		return TRUE;
	if (!strcmp(p->type, "message"))
		return TRUE;
	if (is_text_body(p) && !p->filename)
		return FALSE;
	return TRUE;
}

/* The part to show: in an alternative, the richest we take (HTML if wanted); in a
 * related, its root; in a mixed, its first. */
static const Part *best_in(const Part *p, gboolean html, gboolean *is_html)
{
	if (!p)
		return NULL;
	if (!strcmp(p->type, "multipart") && p->kids) {
		if (!strcmp(p->subtype, "alternative")) {
			const Part *plain = NULL, *rich = NULL;
			for (guint i = 0; i < p->kids->len; i++) {
				gboolean h = FALSE;
				const Part *b = best_in(p->kids->pdata[i], html, &h);
				if (!b)
					continue;
				if (h)
					rich = b;
				else if (!plain)
					plain = b;
			}
			if (rich && (html || !plain)) {
				*is_html = TRUE;
				return rich;
			}
			*is_html = FALSE;
			return plain;
		}
		if (!strcmp(p->subtype, "related")) {
			const char *start = mime_param(p, "start");
			if (start) {
				for (guint i = 0; i < p->kids->len; i++) {
					const Part *k = p->kids->pdata[i];
					if (k->cid && strstr(start, k->cid))
						return best_in(k, html, is_html);
				}
			}
			return p->kids->len ? best_in(p->kids->pdata[0], html, is_html) : NULL;
		}
		for (guint i = 0; i < p->kids->len; i++) {
			const Part *k = p->kids->pdata[i];
			if (k->disposition && !strcmp(k->disposition, "attachment"))
				continue;
			const Part *b = best_in(k, html, is_html);
			if (b)
				return b;
		}
		return NULL;
	}
	if (!is_text_body(p) || (p->disposition && !strcmp(p->disposition, "attachment")))
		return NULL;
	*is_html = !strcmp(p->subtype, "html");
	return p;
}

const Part *mime_best_text(Message *m, gboolean prefer_html, gboolean *is_html)
{
	gboolean h = FALSE;
	const Part *p = best_in(m->root, prefer_html, &h);
	if (is_html)
		*is_html = h;
	return p;
}

static void collect_attachments(const Part *p, const Part *shown, GPtrArray *out)
{
	if (p == shown)
		return;
	if (!strcmp(p->type, "multipart") && p->kids) {
		for (guint i = 0; i < p->kids->len; i++)
			collect_attachments(p->kids->pdata[i], shown, out);
		return;
	}
	/* a message inside: one attachment (opened as its own file) */
	if (!strcmp(p->type, "message")) {
		g_ptr_array_add(out, (gpointer)p);
		return;
	}
	if (out->len < 400 && (p->body_len > 0 || p->filename))
		g_ptr_array_add(out, (gpointer)p);
}

void mime_attachments(Message *m, GPtrArray *out)
{
	gboolean h;
	const Part *shown = mime_best_text(m, TRUE, &h);
	const Part *plain = mime_best_text(m, FALSE, &h);
	GPtrArray *all = g_ptr_array_new();
	collect_attachments(m->root, shown, all);
	for (guint i = 0; i < all->len; i++) {
		const Part *p = all->pdata[i];
		if (p == plain || p == shown)
			continue;
		/* the other half of an alternative isn't an attachment */
		if (p->parent && !g_strcmp0(p->parent->subtype, "alternative") && is_text_body(p) && !p->filename)
			continue;
		/* nor is a text part with no name shown nowhere (signatures, footers): keep those */
		g_ptr_array_add(out, (gpointer)p);
	}
	g_ptr_array_free(all, TRUE);
}

static const Part *find_cid(const Part *p, const char *cid)
{
	if (p->cid && !strcmp(p->cid, cid))
		return p;
	if (p->kids)
		for (guint i = 0; i < p->kids->len; i++) {
			const Part *r = find_cid(p->kids->pdata[i], cid);
			if (r)
				return r;
		}
	return NULL;
}

const Part *mime_find_cid(Message *m, const char *cid)
{
	return cid && *cid ? find_cid(m->root, cid) : NULL;
}

/* ---- format=flowed (RFC 3676) ---- */

char *flowed_to_text(const char *text, gboolean delsp)
{
	GString *o = g_string_new(NULL);
	gchar **lines = g_strsplit(text, "\n", -1);
	int prev_depth = -1;
	gboolean joining = FALSE;
	for (int i = 0; lines[i]; i++) {
		char *l = lines[i];
		int depth = 0;
		while (l[depth] == '>')
			depth++;
		char *c = l + depth;
		if (*c == ' ')                       /* space-stuffing */
			c++;
		gboolean sig = !strcmp(c, "-- ");
		gsize n = strlen(c);
		gboolean soft = !sig && n > 0 && c[n - 1] == ' ';
		if (joining && depth == prev_depth) {
			/* continue the paragraph */
		} else {
			if (i > 0)
				g_string_append_c(o, '\n');
			for (int d = 0; d < depth; d++)
				g_string_append_c(o, '>');
			if (depth)
				g_string_append_c(o, ' ');
		}
		if (soft && delsp)
			g_string_append_len(o, c, n - 1);
		else
			g_string_append(o, c);
		joining = soft;
		prev_depth = depth;
	}
	g_strfreev(lines);
	return g_string_free(o, FALSE);
}

/* ---- HTML as text ---- */

static const struct { const char *name; const char *text; } ENTITIES[] = {
	{"nbsp", " "}, {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"},
	{"copy", "©"}, {"reg", "®"}, {"trade", "™"}, {"hellip", "…"}, {"mdash", "—"}, {"ndash", "–"},
	{"lsquo", "‘"}, {"rsquo", "’"}, {"ldquo", "“"}, {"rdquo", "”"}, {"bull", "•"}, {"middot", "·"},
	{"euro", "€"}, {"pound", "£"}, {"yen", "¥"}, {"cent", "¢"}, {"deg", "°"}, {"times", "×"},
	{"divide", "÷"}, {"laquo", "«"}, {"raquo", "»"}, {"zwnj", ""}, {"zwj", ""}, {"shy", ""},
	{"eacute", "é"}, {"egrave", "è"}, {"aacute", "á"}, {"agrave", "à"}, {"ouml", "ö"}, {"uuml", "ü"},
	{"auml", "ä"}, {"szlig", "ß"}, {"ccedil", "ç"}, {"ntilde", "ñ"}, {"oacute", "ó"}, {"iacute", "í"},
	{"uacute", "ú"}, {"emsp", " "}, {"ensp", " "}, {"thinsp", " "}, {"rarr", "→"}, {"larr", "←"},
};

/* "&amp;" etc. at p; appends the character and returns how far it read (0: not one). */
static int entity(const char *p, GString *o)
{
	if (p[1] == '#') {
		const char *q = p + 2;
		gunichar c;
		char *e;
		if (*q == 'x' || *q == 'X')
			c = (gunichar)strtoul(q + 1, &e, 16);
		else
			c = (gunichar)strtoul(q, &e, 10);
		if (e == q || e - p > 12)
			return 0;
		if (*e == ';')
			e++;
		if (c == 0 || c > 0x10ffff || (c >= 0xd800 && c < 0xe000))
			c = 0xfffd;
		if (c == 0xa0)
			c = ' ';
		if (c >= 0x20 || c == '\n' || c == '\t')
			g_string_append_unichar(o, c);
		return e - p;
	}
	for (gsize i = 0; i < G_N_ELEMENTS(ENTITIES); i++) {
		gsize l = strlen(ENTITIES[i].name);
		if (!strncmp(p + 1, ENTITIES[i].name, l)) {
			g_string_append(o, ENTITIES[i].text);
			return 1 + l + (p[1 + l] == ';');
		}
	}
	return 0;
}

static char *attr_value(const char *tag, gsize len, const char *name)
{
	char *t = g_strndup(tag, len);
	char *low = g_ascii_strdown(t, -1);
	char *r = NULL;
	gsize nl = strlen(name);
	for (char *p = low; (p = strstr(p, name)); p += nl) {
		if (p > low && (g_ascii_isalnum(p[-1]) || p[-1] == '-'))
			continue;
		char *q = p + nl;
		while (*q == ' ')
			q++;
		if (*q != '=')
			continue;
		q++;
		while (*q == ' ')
			q++;
		char *orig = t + (q - low);
		char quote = (*orig == '"' || *orig == '\'') ? *orig : 0;
		if (quote)
			orig++;
		char *e = orig;
		while (*e && (quote ? *e != quote : (*e != ' ' && *e != '>')))
			e++;
		GString *v = g_string_new(NULL);
		for (char *c = orig; c < e; c++) {
			int k = *c == '&' ? entity(c, v) : 0;
			if (k)
				c += k - 1;
			else
				g_string_append_c(v, *c);
		}
		r = g_strstrip(g_string_free(v, FALSE));
		break;
	}
	g_free(low);
	g_free(t);
	return r;
}

static void nl(GString *o, int want)
{
	/* make sure the text ends with at least `want` line breaks (no trailing spaces) */
	while (o->len && o->str[o->len - 1] == ' ')
		g_string_truncate(o, o->len - 1);
	if (!o->len)
		return;
	int have = 0;
	for (gssize i = o->len - 1; i >= 0 && o->str[i] == '\n'; i--)
		have++;
	while (have++ < want)
		g_string_append_c(o, '\n');
}

char *html_to_text(const char *html, gsize len)
{
	GString *o = g_string_sized_new(len / 2 + 16);
	const char *p = html, *end = html + len;
	int pre = 0, skip = 0, quote = 0, list = 0;
	char *href = NULL;
	gsize href_start = 0;
	while (p < end) {
		if (*p == '<') {
			if (end - p >= 4 && !strncmp(p, "<!--", 4)) {
				const char *e = g_strstr_len(p + 4, end - p - 4, "-->");
				p = e ? e + 3 : end;
				continue;
			}
			const char *e = memchr(p, '>', end - p);
			if (!e)
				break;
			const char *t = p + 1;
			gboolean close = *t == '/';
			if (close)
				t++;
			char name[16];
			int k = 0;
			while (t < e && k < 15 && (g_ascii_isalnum(*t)))
				name[k++] = g_ascii_tolower(*t++);
			name[k] = 0;
			if (!strcmp(name, "script") || !strcmp(name, "style") || !strcmp(name, "head") || !strcmp(name, "title")) {
				skip += close ? -1 : 1;
				if (skip < 0)
					skip = 0;
			} else if (skip) {
				/* nothing */
			} else if (!strcmp(name, "br")) {
				g_string_append_c(o, '\n');
			} else if (!strcmp(name, "p") || !strcmp(name, "h1") || !strcmp(name, "h2") || !strcmp(name, "h3") ||
				   !strcmp(name, "h4") || !strcmp(name, "h5") || !strcmp(name, "h6") || !strcmp(name, "table")) {
				nl(o, 2);
			} else if (!strcmp(name, "div") || !strcmp(name, "tr") || !strcmp(name, "dt") || !strcmp(name, "dd") ||
				   !strcmp(name, "ul") || !strcmp(name, "ol") || !strcmp(name, "center") || !strcmp(name, "section") ||
				   !strcmp(name, "article") || !strcmp(name, "header") || !strcmp(name, "footer")) {
				nl(o, 1);
				if (!strcmp(name, "ul") || !strcmp(name, "ol"))
					list += close ? -1 : 1;
			} else if (!strcmp(name, "li")) {
				if (!close) {
					nl(o, 1);
					for (int i = 1; i < list; i++)
						g_string_append(o, "  ");
					g_string_append(o, "• ");
				}
			} else if (!strcmp(name, "td") || !strcmp(name, "th")) {
				if (close)
					g_string_append_c(o, ' ');
			} else if (!strcmp(name, "hr")) {
				nl(o, 1);
				g_string_append(o, "————————\n");
			} else if (!strcmp(name, "pre")) {
				pre += close ? -1 : 1;
				nl(o, 1);
			} else if (!strcmp(name, "blockquote")) {
				nl(o, 1);
				quote += close ? -1 : 1;
				if (quote < 0)
					quote = 0;
			} else if (!strcmp(name, "a")) {
				if (!close) {
					g_free(href);
					href = attr_value(p, e - p + 1, "href");
					href_start = o->len;
				} else if (href) {
					const char *shown = o->str + MIN(href_start, o->len);
					if ((g_str_has_prefix(href, "http") || g_str_has_prefix(href, "mailto:")) && !strstr(shown, href) &&
					    strlen(href) < 400) {
						const char *h = g_str_has_prefix(href, "mailto:") ? href + 7 : href;
						if (strcmp(shown, h))
							g_string_append_printf(o, " <%s>", h);
					}
					g_clear_pointer(&href, g_free);
				}
			} else if (!strcmp(name, "img") && !close) {
				char *alt = attr_value(p, e - p + 1, "alt");
				if (alt && *alt)
					g_string_append_printf(o, "[%s]", alt);
				g_free(alt);
			}
			p = e + 1;
			continue;
		}
		if (skip) {
			p++;
			continue;
		}
		if (*p == '&') {
			int k = entity(p, o);
			if (k) {
				p += k;
				continue;
			}
		}
		if (!pre && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
			if (o->len && o->str[o->len - 1] != ' ' && o->str[o->len - 1] != '\n')
				g_string_append_c(o, ' ');
			p++;
			continue;
		}
		if (*p == '\r') {
			p++;
			continue;
		}
		if (quote && (o->len == 0 || o->str[o->len - 1] == '\n')) {
			for (int i = 0; i < quote; i++)
				g_string_append_c(o, '>');
			g_string_append_c(o, ' ');
		}
		g_string_append_c(o, *p++);
	}
	g_free(href);
	/* tidy: no more than one blank line in a row, no spaces at line ends */
	GString *t = g_string_sized_new(o->len);
	int blank = 0;
	gchar **lines = g_strsplit(o->str, "\n", -1);
	for (int i = 0; lines[i]; i++) {
		g_strchomp(lines[i]);
		char *l = lines[i];
		while (*l == ' ' && !pre)
			l++;
		if (!*l) {
			if (t->len && ++blank > 1)
				continue;
		} else {
			blank = 0;
		}
		g_string_append(t, l);
		g_string_append_c(t, '\n');
	}
	g_strfreev(lines);
	g_string_free(o, TRUE);
	while (t->len && t->str[t->len - 1] == '\n')
		g_string_truncate(t, t->len - 1);
	char *r = g_string_free(t, FALSE);
	if (!g_utf8_validate(r, -1, NULL)) {
		char *v = g_utf8_make_valid(r, -1);
		g_free(r);
		r = v;
	}
	return r;
}

/* The start of a message as the list shows it: no quoted lines, no "On ... wrote:",
 * one line of words. */
char *make_preview(const char *text, int max)
{
	GString *o = g_string_new(NULL);
	gchar **lines = g_strsplit(text ? text : "", "\n", -1);
	for (int i = 0; lines[i] && (int)o->len < max * 4; i++) {
		char *l = g_strstrip(lines[i]);
		if (!*l || *l == '>' || g_str_has_prefix(l, "-- ") || !strcmp(l, "--"))
			continue;
		gsize n = strlen(l);
		if (n > 6 && !strcmp(l + n - 6, "wrote:"))
			continue;
		if (o->len)
			g_string_append_c(o, ' ');
		g_string_append(o, l);
	}
	g_strfreev(lines);
	char *sq = str_squash(o->str);
	g_string_free(o, TRUE);
	char *r = str_ellipsize(sq, max);
	g_free(sq);
	return r;
}

gboolean html_has_remote(const char *html)
{
	static GRegex *re;
	if (!re)
		re = g_regex_new("(\\b(src|background|srcset|poster|data|lowsrc|dynsrc)\\s*=\\s*[\"']?\\s*(https?:|ftp:)?//)|"
				 "(url\\s*\\(\\s*[\"']?\\s*(https?:)?//)|(@import)|(<link\\b[^>]*\\bhref\\s*=)|(<(iframe|frame|object|embed|video|audio)\\b)",
				 G_REGEX_CASELESS | G_REGEX_OPTIMIZE, 0, NULL);
	return html && re && g_regex_match(re, html, 0, NULL);
}

/* ---- Addresses ---- */

void addr_free(Addr *a)
{
	if (!a)
		return;
	g_free(a->name);
	g_free(a->addr);
	g_free(a);
}

void addr_list_free(GPtrArray *a)
{
	if (a)
		g_ptr_array_free(a, TRUE);
}

static void add_addr(GPtrArray *out, GString *phrase, GString *angle, GString *comment, gboolean had_angle)
{
	char *ph = str_squash(phrase->str), *an = str_squash(angle->str), *cm = str_squash(comment->str);
	Addr *a = NULL;
	if (had_angle && *an) {
		a = g_new0(Addr, 1);
		a->addr = g_strdup(an);
		if (*ph)
			a->name = rfc2047_decode(ph);
		else if (*cm)
			a->name = rfc2047_decode(cm);
	} else if (*ph) {
		/* a bare address; spaces inside aren't allowed: take the first word with an @ */
		gchar **w = g_strsplit(ph, " ", -1);
		const char *pick = w[0];
		for (int i = 0; w[i]; i++)
			if (strchr(w[i], '@')) {
				pick = w[i];
				break;
			}
		a = g_new0(Addr, 1);
		a->addr = g_strdup(pick);
		if (*cm)
			a->name = rfc2047_decode(cm);
		g_strfreev(w);
	}
	if (a) {
		if (a->name && (!*a->name || !strcmp(a->name, a->addr)))
			g_clear_pointer(&a->name, g_free);
		g_ptr_array_add(out, a);
	}
	g_free(ph);
	g_free(an);
	g_free(cm);
	g_string_truncate(phrase, 0);
	g_string_truncate(angle, 0);
	g_string_truncate(comment, 0);
}

GPtrArray *addr_parse(const char *s)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)addr_free);
	if (!s)
		return out;
	GString *phrase = g_string_new(NULL), *angle = g_string_new(NULL), *comment = g_string_new(NULL);
	gboolean had_angle = FALSE;
	for (const char *p = s; *p;) {
		if (*p == '"') {
			p++;
			while (*p && *p != '"') {
				if (*p == '\\' && p[1])
					p++;
				g_string_append_c(phrase, *p++);
			}
			if (*p)
				p++;
			g_string_append_c(phrase, ' ');
		} else if (*p == '(') {
			int depth = 0;
			do {
				if (*p == '\\' && p[1])
					p++;
				else if (*p == '(')
					depth++;
				else if (*p == ')')
					depth--;
				if (depth > 1 || (depth == 1 && *p != '('))
					g_string_append_c(comment, *p);
				p++;
			} while (*p && depth > 0);
		} else if (*p == '<') {
			p++;
			g_string_truncate(angle, 0);
			while (*p && *p != '>') {
				if (*p != ' ' && *p != '\t')
					g_string_append_c(angle, *p);
				p++;
			}
			if (*p)
				p++;
			had_angle = TRUE;
		} else if (*p == ',' || *p == ';' || *p == '\n') {
			add_addr(out, phrase, angle, comment, had_angle);
			had_angle = FALSE;
			p++;
		} else if (*p == ':' && !had_angle && !strchr(phrase->str, '@')) {
			/* "Group name:" — the members follow */
			g_string_truncate(phrase, 0);
			p++;
		} else {
			g_string_append_c(phrase, *p++);
		}
	}
	add_addr(out, phrase, angle, comment, had_angle);
	g_string_free(phrase, TRUE);
	g_string_free(angle, TRUE);
	g_string_free(comment, TRUE);
	return out;
}

char *addr_format(const Addr *a)
{
	if (!a->name || !*a->name)
		return g_strdup(a->addr);
	if (strpbrk(a->name, ",;<>@:\"()[]\\")) {
		char *q = imap_quote(a->name);
		char *r = g_strdup_printf("%s <%s>", q, a->addr);
		g_free(q);
		return r;
	}
	return g_strdup_printf("%s <%s>", a->name, a->addr);
}

char *addr_list_format(GPtrArray *list)
{
	GString *o = g_string_new(NULL);
	for (guint i = 0; list && i < list->len; i++) {
		char *f = addr_format(list->pdata[i]);
		if (o->len)
			g_string_append(o, ", ");
		g_string_append(o, f);
		g_free(f);
	}
	return g_string_free(o, FALSE);
}

gboolean addr_valid(const char *a)
{
	if (!a)
		return FALSE;
	const char *at = strrchr(a, '@');
	if (!at || at == a || !at[1] || strchr(at + 1, '@') || strlen(a) > 254)
		return FALSE;
	for (const char *p = a; *p; p++)
		if ((unsigned char)*p <= ' ' || *p == '<' || *p == '>' || *p == ',' || *p == ';' || *p == '"' || *p == '\\')
			return FALSE;
	return strchr(at, '.') != NULL || !strcmp(at + 1, "localhost");
}
