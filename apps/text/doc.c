/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Reading and writing a document's file, keeping its text encoding and line endings
 * as they were.
 *
 * UTF-8 (with or without a byte-order mark) and UTF-16 with one are read as such.
 * Anything else is an older file: Windows Latin 1 (ISO-8859-1 and Windows' additions),
 * or Mac Roman where it has the classic Mac's line endings or bytes Windows doesn't
 * use. The tables are here, so nothing depends on iconv's modules, and no file is
 * refused for its encoding: every byte means something in both. */
#include "text.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_BYTES (48 * 1024 * 1024)    /* more would swamp a G4 */

/* Mac Roman's upper half, 0x80 to 0xFF. */
static const guint16 mac_roman[128] = {
	0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,
	0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
	0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
	0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
	0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,
	0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
	0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,
	0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
	0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
	0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,
	0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
	0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
	0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
	0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
	0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7,
};

/* Windows' additions to ISO-8859-1, 0x80 to 0x9F. The five it leaves unused keep
 * ISO-8859-1's meaning (control characters), so every file comes back unchanged. */
static const guint16 win_latin1[32] = {
	0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
	0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
	0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
	0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
};

static const char *const names[ENC_COUNT] = {
	"Unicode (UTF-8)", "Western (Windows Latin 1)", "Western (Mac Roman)",
	"Unicode (UTF-16)", "Unicode (UTF-16)",
};
static const char *const shorts[ENC_COUNT] = {
	"UTF-8", "Windows Latin 1", "Mac Roman", "UTF-16", "UTF-16",
};

const char *enc_name(Enc e) { return e >= 0 && e < ENC_COUNT ? names[e] : "?"; }
const char *enc_short(Enc e) { return e >= 0 && e < ENC_COUNT ? shorts[e] : "?"; }

const char *eol_name(Eol e)
{
	return e == EOL_CRLF ? "Windows (CRLF)" : e == EOL_CR ? "Classic Mac (CR)" : "Unix (LF)";
}

const char *eol_short(Eol e)
{
	return e == EOL_CRLF ? "CRLF" : e == EOL_CR ? "CR" : "LF";
}

/* ---- Reading ---- */

static gunichar upper_half(Enc e, guchar c)
{
	if (e == ENC_MAC_ROMAN)
		return mac_roman[c - 0x80];
	return c < 0xA0 ? win_latin1[c - 0x80] : c;
}

static char *from_8bit(const guchar *s, gsize n, Enc e, gsize *len)
{
	GString *out = g_string_sized_new(n + n / 8 + 16);
	for (gsize i = 0; i < n; i++) {
		if (s[i] < 0x80)
			g_string_append_c(out, (char)s[i]);
		else
			g_string_append_unichar(out, upper_half(e, s[i]));
	}
	*len = out->len;
	return g_string_free(out, FALSE);
}

static char *from_utf16(const guchar *s, gsize n, gboolean big, gsize *len, GError **error)
{
	gsize units = n / 2;
	gunichar2 *u = g_new(gunichar2, units + 1);
	for (gsize i = 0; i < units; i++)
		u[i] = big ? (gunichar2)(s[2 * i] << 8 | s[2 * i + 1]) : (gunichar2)(s[2 * i + 1] << 8 | s[2 * i]);
	glong written = 0;
	char *out = g_utf16_to_utf8(u, (glong)units, NULL, &written, error);
	g_free(u);
	if (out)
		*len = (gsize)written;
	return out;
}

/* Old Mac files: CR line ends and no LF, or bytes Windows Latin 1 leaves unused. */
static Enc guess_8bit(const guchar *s, gsize n)
{
	gboolean cr = FALSE, lf = FALSE;
	for (gsize i = 0; i < n; i++) {
		guchar c = s[i];
		if (c == '\n')
			lf = TRUE;
		else if (c == '\r')
			cr = TRUE;
		else if (c == 0x81 || c == 0x8D || c == 0x8F || c == 0x90 || c == 0x9D)
			return ENC_MAC_ROMAN;
	}
	return cr && !lf ? ENC_MAC_ROMAN : ENC_WIN_LATIN1;
}

/* The first line ending says which the file uses; all become \n in the text. */
static Eol normalise_eols(char *s, gsize *len)
{
	char *nl = memchr(s, '\n', *len), *cr = memchr(s, '\r', *len);
	if (!cr)
		return EOL_LF;
	Eol eol = (nl && nl < cr) ? EOL_LF : (cr + 1 < s + *len && cr[1] == '\n') ? EOL_CRLF : EOL_CR;
	char *w = cr;
	for (char *r = cr; r < s + *len; r++) {
		if (*r == '\r') {
			*w++ = '\n';
			if (r + 1 < s + *len && r[1] == '\n')
				r++;
		} else {
			*w++ = *r;
		}
	}
	*w = '\0';
	*len = (gsize)(w - s);
	return eol;
}

char *file_load(const char *path, Enc force, gsize *len, Format *fmt, GError **error)
{
	char *raw = NULL;
	gsize n = 0;
	if (!g_file_get_contents(path, &raw, &n, error))
		return NULL;
	if (n > MAX_BYTES) {
		g_free(raw);
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
			    "It's %lu MB: too big to open here.", (unsigned long)(n >> 20));
		return NULL;
	}
	const guchar *s = (const guchar *)raw;
	fmt->bom = FALSE;
	fmt->eol = EOL_LF;
	Enc e = force;
	gsize skip = 0;

	if (n >= 3 && s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF && (e == ENC_AUTO || e == ENC_UTF8)) {
		e = ENC_UTF8;
		fmt->bom = TRUE;
		skip = 3;
	} else if (n >= 2 && ((s[0] == 0xFF && s[1] == 0xFE) || (s[0] == 0xFE && s[1] == 0xFF)) && e == ENC_AUTO) {
		e = s[0] == 0xFF ? ENC_UTF16LE : ENC_UTF16BE;
		fmt->bom = TRUE;
		skip = 2;
	}

	char *text = NULL;
	if (e == ENC_UTF16LE || e == ENC_UTF16BE) {
		text = from_utf16(s + skip, n - skip, e == ENC_UTF16BE, len, error);
		if (!text) {
			g_free(raw);
			return NULL;
		}
		g_free(raw);
	} else {
		/* A program or a picture, not text: GTK can't hold the zero bytes anyway. */
		if (memchr(s + skip, 0, n - skip)) {
			g_free(raw);
			g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
					    "It isn't a text file: it looks like a program, a picture or other data.");
			return NULL;
		}
		if (e == ENC_AUTO)
			e = g_utf8_validate_len(raw + skip, n - skip, NULL) ? ENC_UTF8 : guess_8bit(s + skip, n - skip);
		if (e == ENC_UTF8 && !g_utf8_validate_len(raw + skip, n - skip, NULL))
			e = guess_8bit(s + skip, n - skip);
		if (e == ENC_UTF8) {
			if (skip)
				memmove(raw, raw + skip, n - skip + 1);
			text = raw;
			*len = n - skip;
		} else {
			text = from_8bit(s + skip, n - skip, e, len);
			g_free(raw);
		}
	}
	fmt->enc = e;
	fmt->eol = normalise_eols(text, len);
	return text;
}

/* ---- Writing ---- */

static int to_8bit(gunichar c, Enc e)
{
	if (c < 0x80)
		return (int)c;
	if (e == ENC_MAC_ROMAN) {
		for (int i = 0; i < 128; i++)
			if (mac_roman[i] == c)
				return 0x80 + i;
		return -1;
	}
	if (c >= 0xA0 && c <= 0xFF)
		return (int)c;
	for (int i = 0; i < 32; i++)
		if (win_latin1[i] == c)
			return 0x80 + i;
	return -1;
}

static char *encode(const char *text, gsize len, const Format *fmt, gsize *out_len, GError **error)
{
	GString *out = g_string_sized_new(len + len / 16 + 16);
	const char *nl = fmt->eol == EOL_CRLF ? "\r\n" : fmt->eol == EOL_CR ? "\r" : "\n";
	Enc e = fmt->enc;

	if (e == ENC_UTF8) {
		if (fmt->bom)
			g_string_append(out, "\xEF\xBB\xBF");
		if (fmt->eol == EOL_LF) {
			g_string_append_len(out, text, (gssize)len);
		} else {
			const char *p = text, *end = text + len, *q;
			while ((q = memchr(p, '\n', (size_t)(end - p)))) {
				g_string_append_len(out, p, q - p);
				g_string_append(out, nl);
				p = q + 1;
			}
			g_string_append_len(out, p, end - p);
		}
	} else if (e == ENC_UTF16LE || e == ENC_UTF16BE) {
		gboolean big = e == ENC_UTF16BE;
		if (fmt->bom)
			g_string_append_len(out, big ? "\xFE\xFF" : "\xFF\xFE", 2);
		glong units = 0;
		gunichar2 *u = g_utf8_to_utf16(text, (glong)len, NULL, &units, error);
		if (!u) {
			g_string_free(out, TRUE);
			return NULL;
		}
		for (glong i = 0; i < units; i++) {
			gunichar2 c = u[i];
			for (int k = 0; k < (c == '\n' ? (int)strlen(nl) : 1); k++) {
				gunichar2 v = c == '\n' ? (gunichar2)nl[k] : c;
				char b[2] = {big ? (char)(v >> 8) : (char)(v & 0xFF), big ? (char)(v & 0xFF) : (char)(v >> 8)};
				g_string_append_len(out, b, 2);
			}
		}
		g_free(u);
	} else {
		for (const char *p = text; p < text + len; p = g_utf8_next_char(p)) {
			gunichar c = g_utf8_get_char(p);
			if (c == '\n') {
				g_string_append(out, nl);
				continue;
			}
			int b = to_8bit(c, e);
			if (b < 0) {
				char ch[8] = {0};
				g_unichar_to_utf8(c, ch);
				g_set_error(error, G_CONVERT_ERROR, G_CONVERT_ERROR_ILLEGAL_SEQUENCE,
					    "“%s” can't be written in %s.", ch, enc_name(e));
				g_string_free(out, TRUE);
				return NULL;
			}
			g_string_append_c(out, (char)b);
		}
	}
	*out_len = out->len;
	return g_string_free(out, FALSE);
}

gboolean file_save(const char *path, const char *text, gsize len, const Format *fmt, GError **error)
{
	gsize n = 0;
	g_autofree char *data = encode(text, len, fmt, &n, error);
	if (!data)
		return FALSE;
	/* Through a link to the file it names, not over the link. GIO's replace keeps
	 * the file's permissions (a script stays executable) and its owner. */
	g_autofree char *real = realpath(path, NULL);
	g_autoptr(GFile) f = g_file_new_for_path(real ? real : path);
	return g_file_replace_contents(f, data, n, NULL, FALSE, G_FILE_CREATE_NONE, NULL, NULL, error);
}
