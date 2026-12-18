/* SPDX-License-Identifier: GPL-2.0-or-later */
/* vCards (RFC 2426, 3.0, and RFC 6350, 4.0; 2.1 is read too).
 *
 * A card is kept as its lines, each with its group, name, parameters and value as
 * written, so that saving a card changes only what was edited: the lines Contacts
 * doesn't show (an iPhone's custom ringtone, a social profile) are written back as
 * they came. Text values are unescaped (\n \, \; \\) only when asked for. */
#include "contacts.h"

#include <string.h>

void vprop_free(VProp *p)
{
	if (!p)
		return;
	g_free(p->group);
	g_free(p->name);
	g_ptr_array_unref(p->params);
	g_free(p->value);
	g_free(p);
}

VProp *vprop_new(const char *name, const char *value)
{
	VProp *p = g_new0(VProp, 1);
	p->name = g_ascii_strup(name, -1);
	p->params = g_ptr_array_new_with_free_func(g_free);
	p->value = g_strdup(value ? value : "");
	return p;
}

static VProp *vprop_copy(VProp *s)
{
	VProp *p = vprop_new(s->name, s->value);
	p->group = g_strdup(s->group);
	for (guint i = 0; i < s->params->len; i++)
		g_ptr_array_add(p->params, g_strdup(s->params->pdata[i]));
	return p;
}

VCard *vcard_new(const char *version)
{
	VCard *c = g_new0(VCard, 1);
	c->props = g_ptr_array_new_with_free_func((GDestroyNotify)vprop_free);
	c->version = g_strdup(version ? version : "3.0");
	return c;
}

void vcard_free(VCard *c)
{
	if (!c)
		return;
	g_ptr_array_unref(c->props);
	g_free(c->version);
	g_free(c);
}

VCard *vcard_copy(VCard *s)
{
	VCard *c = vcard_new(s->version);
	for (guint i = 0; i < s->props->len; i++)
		g_ptr_array_add(c->props, vprop_copy(s->props->pdata[i]));
	return c;
}

/* ---- Reading ---- */

/* Lines, unfolded (a line starting with a space or tab continues the one before), and
 * quoted-printable's soft breaks (a line ending in "=") joined. */
static GPtrArray *unfold(const char *text)
{
	GPtrArray *lines = g_ptr_array_new_with_free_func(g_free);
	GString *cur = NULL;
	const char *p = text;
	if ((guchar)p[0] == 0xef && (guchar)p[1] == 0xbb && (guchar)p[2] == 0xbf)
		p += 3;
	while (*p) {
		const char *e = p;
		while (*e && *e != '\r' && *e != '\n')
			e++;
		if ((*p == ' ' || *p == '\t') && cur) {
			g_string_append_len(cur, p + 1, e - p - 1);
		} else if (cur && cur->len && cur->str[cur->len - 1] == '=' && strstr(cur->str, "QUOTED-PRINTABLE")) {
			g_string_truncate(cur, cur->len - 1);
			g_string_append_len(cur, p, e - p);
		} else {
			if (cur)
				g_ptr_array_add(lines, g_string_free(cur, FALSE));
			cur = g_string_new_len(p, e - p);
		}
		if (*e == '\r')
			e++;
		if (*e == '\n')
			e++;
		p = e;
	}
	if (cur)
		g_ptr_array_add(lines, g_string_free(cur, FALSE));
	return lines;
}

static VProp *parse_line(const char *line)
{
	/* The first colon outside quotes ends the name and parameters. */
	gboolean quoted = FALSE;
	const char *colon = NULL;
	for (const char *p = line; *p; p++) {
		if (*p == '"')
			quoted = !quoted;
		else if (*p == ':' && !quoted) {
			colon = p;
			break;
		}
	}
	if (!colon || colon == line)
		return NULL;
	g_autofree char *head = g_strndup(line, colon - line);
	VProp *v = g_new0(VProp, 1);
	v->params = g_ptr_array_new_with_free_func(g_free);
	v->value = g_strdup(colon + 1);
	/* name;param;param, minding quotes */
	GPtrArray *bits = g_ptr_array_new_with_free_func(g_free);
	quoted = FALSE;
	const char *start = head;
	for (const char *p = head;; p++) {
		if (*p == '"')
			quoted = !quoted;
		if ((*p == ';' && !quoted) || !*p) {
			g_ptr_array_add(bits, g_strndup(start, p - start));
			if (!*p)
				break;
			start = p + 1;
		}
	}
	char *name = bits->pdata[0];
	char *dot = strchr(name, '.');
	if (dot) {
		v->group = g_strndup(name, dot - name);
		name = dot + 1;
	}
	v->name = g_ascii_strup(name, -1);
	for (guint i = 1; i < bits->len; i++)
		if (*(char *)bits->pdata[i])
			g_ptr_array_add(v->params, g_strdup(bits->pdata[i]));
	g_ptr_array_unref(bits);
	return v;
}

GPtrArray *vcard_parse(const char *text)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)vcard_free);
	if (!text)
		return out;
	g_autoptr(GPtrArray) lines = unfold(text);
	VCard *cur = NULL;
	for (guint i = 0; i < lines->len; i++) {
		VProp *p = parse_line(lines->pdata[i]);
		if (!p)
			continue;
		if (!strcmp(p->name, "BEGIN") && !g_ascii_strcasecmp(p->value, "VCARD")) {
			vcard_free(cur);
			cur = vcard_new("3.0");
		} else if (!strcmp(p->name, "END") && !g_ascii_strcasecmp(p->value, "VCARD")) {
			if (cur)
				g_ptr_array_add(out, cur);
			cur = NULL;
		} else if (cur && !strcmp(p->name, "VERSION")) {
			g_free(cur->version);
			cur->version = g_strdup(!strcmp(p->value, "4.0") ? "4.0" : "3.0");
		} else if (cur) {
			g_ptr_array_add(cur->props, p);
			p = NULL;
		}
		vprop_free(p);
	}
	vcard_free(cur);
	return out;
}

/* ---- Writing ---- */

static void fold(GString *out, const char *line)
{
	/* At most 75 bytes a line, not splitting a UTF-8 character. */
	gsize len = strlen(line), at = 0, limit = 75;
	while (len - at > limit) {
		gsize cut = at + limit;
		while (cut > at && ((guchar)line[cut] & 0xc0) == 0x80)
			cut--;
		g_string_append_len(out, line + at, cut - at);
		g_string_append(out, "\r\n ");
		at = cut;
		limit = 74;
	}
	g_string_append(out, line + at);
	g_string_append(out, "\r\n");
}

char *vcard_write(VCard *c)
{
	GString *s = g_string_new("BEGIN:VCARD\r\n");
	g_string_append_printf(s, "VERSION:%s\r\n", c->version ? c->version : "3.0");
	for (guint i = 0; i < c->props->len; i++) {
		VProp *p = c->props->pdata[i];
		GString *l = g_string_new("");
		if (p->group)
			g_string_append_printf(l, "%s.", p->group);
		g_string_append(l, p->name);
		for (guint k = 0; k < p->params->len; k++)
			g_string_append_printf(l, ";%s", (char *)p->params->pdata[k]);
		g_string_append_c(l, ':');
		g_string_append(l, p->value);
		fold(s, l->str);
		g_string_free(l, TRUE);
	}
	g_string_append(s, "END:VCARD\r\n");
	return g_string_free(s, FALSE);
}

/* ---- Values ---- */

static char *escape(const char *t, gboolean structured)
{
	GString *s = g_string_new("");
	for (const char *p = t ? t : ""; *p; p++) {
		if (*p == '\\')
			g_string_append(s, "\\\\");
		else if (*p == '\n')
			g_string_append(s, "\\n");
		else if (*p == '\r')
			continue;
		else if (*p == ',' || (*p == ';' && structured))
			g_string_append_printf(s, "\\%c", *p);
		else if (*p == ';')
			g_string_append(s, "\\;");
		else
			g_string_append_c(s, *p);
	}
	return g_string_free(s, FALSE);
}

static char *unescape(const char *t, gsize n)
{
	GString *s = g_string_new("");
	for (gsize i = 0; i < n && t[i]; i++) {
		if (t[i] == '\\' && i + 1 < n && t[i + 1]) {
			i++;
			g_string_append_c(s, t[i] == 'n' || t[i] == 'N' ? '\n' : t[i]);
		} else {
			g_string_append_c(s, t[i]);
		}
	}
	return g_string_free(s, FALSE);
}

const char *vprop_param(VProp *p, const char *key)
{
	gsize kl = strlen(key);
	for (guint i = 0; i < p->params->len; i++) {
		const char *s = p->params->pdata[i];
		if (!g_ascii_strncasecmp(s, key, kl) && s[kl] == '=')
			return s + kl + 1;
	}
	return NULL;
}

static char *qp_decode(const char *v)
{
	GString *s = g_string_new("");
	for (const char *p = v; *p; p++) {
		if (*p == '=' && g_ascii_isxdigit(p[1]) && g_ascii_isxdigit(p[2])) {
			g_string_append_c(s, (char)(g_ascii_xdigit_value(p[1]) * 16 + g_ascii_xdigit_value(p[2])));
			p += 2;
		} else {
			g_string_append_c(s, *p);
		}
	}
	return g_string_free(s, FALSE);
}

/* The raw value, decoded from quoted-printable (vCard 2.1) if it was. */
static char *raw(VProp *p)
{
	const char *enc = vprop_param(p, "ENCODING");
	gboolean qp = (enc && !g_ascii_strcasecmp(enc, "QUOTED-PRINTABLE"));
	for (guint i = 0; !qp && i < p->params->len; i++)
		qp = !g_ascii_strcasecmp(p->params->pdata[i], "QUOTED-PRINTABLE");
	char *s = qp ? qp_decode(p->value) : g_strdup(p->value);
	if (!g_utf8_validate(s, -1, NULL)) {
		char *conv = g_convert(s, -1, "UTF-8", "WINDOWS-1252", NULL, NULL, NULL);
		g_free(s);
		s = conv ? conv : g_strdup("");
	}
	return s;
}

char *vprop_text(VProp *p)
{
	g_autofree char *r = raw(p);
	return unescape(r, strlen(r));
}

void vprop_set_text(VProp *p, const char *text)
{
	g_free(p->value);
	p->value = escape(text, FALSE);
	/* No longer quoted-printable. */
	for (guint i = 0; i < p->params->len; i++) {
		const char *s = p->params->pdata[i];
		if (!g_ascii_strcasecmp(s, "QUOTED-PRINTABLE") || !g_ascii_strcasecmp(s, "ENCODING=QUOTED-PRINTABLE") ||
		    !g_ascii_strncasecmp(s, "CHARSET=", 8))
			g_ptr_array_remove_index(p->params, i--);
	}
}

char **vprop_parts(VProp *p)
{
	g_autofree char *r = raw(p);
	GPtrArray *out = g_ptr_array_new();
	const char *start = r;
	for (const char *s = r;; s++) {
		if (*s == '\\' && s[1]) {
			s++;
			continue;
		}
		if (*s == ';' || !*s) {
			g_ptr_array_add(out, unescape(start, s - start));
			if (!*s)
				break;
			start = s + 1;
		}
	}
	g_ptr_array_add(out, NULL);
	return (char **)g_ptr_array_free(out, FALSE);
}

void vprop_set_parts(VProp *p, const char *const *parts, int n)
{
	GString *s = g_string_new("");
	for (int i = 0; i < n; i++) {
		g_autofree char *e = escape(parts[i] ? parts[i] : "", TRUE);
		if (i)
			g_string_append_c(s, ';');
		g_string_append(s, e);
	}
	g_free(p->value);
	p->value = g_string_free(s, FALSE);
}

gboolean vprop_has_type(VProp *p, const char *type)
{
	for (guint i = 0; i < p->params->len; i++) {
		const char *s = p->params->pdata[i];
		const char *v = s;
		if (!g_ascii_strncasecmp(s, "TYPE=", 5))
			v = s + 5;
		else if (strchr(s, '='))
			continue;       /* another parameter; bare ones are 2.1's types */
		g_auto(GStrv) list = g_strsplit(v, ",", -1);
		for (int k = 0; list[k]; k++) {
			char *t = g_strstrip(list[k]);
			if (*t == '"')
				t++;
			gsize n = strlen(t);
			if (n && t[n - 1] == '"')
				t[n - 1] = 0;
			if (!g_ascii_strcasecmp(t, type))
				return TRUE;
		}
	}
	return FALSE;
}

void vprop_add_type(VProp *p, const char *type)
{
	g_ptr_array_add(p->params, g_strdup_printf("TYPE=%s", type));
}

VProp *vcard_get(VCard *c, const char *name)
{
	for (guint i = 0; i < c->props->len; i++) {
		VProp *p = c->props->pdata[i];
		if (!g_ascii_strcasecmp(p->name, name))
			return p;
	}
	return NULL;
}

char *vcard_text(VCard *c, const char *name)
{
	VProp *p = vcard_get(c, name);
	if (!p)
		return NULL;
	char *t = vprop_text(p);
	if (!*g_strstrip(t)) {
		g_free(t);
		return NULL;
	}
	return t;
}

static gboolean group_used(VCard *c, const char *group, VProp *except)
{
	for (guint i = 0; i < c->props->len; i++) {
		VProp *p = c->props->pdata[i];
		if (p != except && p->group && !g_ascii_strcasecmp(p->group, group) &&
		    g_ascii_strncasecmp(p->name, "X-AB", 4))
			return TRUE;
	}
	return FALSE;
}

static void drop_group_labels(VCard *c, const char *group)
{
	for (guint i = 0; i < c->props->len; i++) {
		VProp *p = c->props->pdata[i];
		if (p->group && !g_ascii_strcasecmp(p->group, group) && !g_ascii_strncasecmp(p->name, "X-AB", 4))
			g_ptr_array_remove_index(c->props, i--);
	}
}

void vcard_remove(VCard *c, const char *name)
{
	for (guint i = 0; i < c->props->len; i++) {
		VProp *p = c->props->pdata[i];
		if (g_ascii_strcasecmp(p->name, name))
			continue;
		g_autofree char *group = g_strdup(p->group);
		g_ptr_array_remove_index(c->props, i--);
		if (group && !group_used(c, group, NULL)) {
			drop_group_labels(c, group);
			i = (guint)-1;          /* from the start again: the list changed */
		}
	}
}

void vcard_add(VCard *c, VProp *p)
{
	g_ptr_array_add(c->props, p);
}

/* Apple writes its own labels as _$!<Mobile>!$_. */
static char *apple_label(const char *t)
{
	if (g_str_has_prefix(t, "_$!<") && g_str_has_suffix(t, ">!$_")) {
		g_autofree char *inner = g_strndup(t + 4, strlen(t) - 8);
		if (!strcmp(inner, "HomePage"))
			return g_strdup("home page");
		return g_ascii_strdown(inner, -1);
	}
	return g_strdup(t);
}

char *vcard_label(VCard *c, VProp *p)
{
	if (!p->group)
		return NULL;
	for (guint i = 0; i < c->props->len; i++) {
		VProp *l = c->props->pdata[i];
		if (l->group && !g_ascii_strcasecmp(l->group, p->group) && !g_ascii_strcasecmp(l->name, "X-ABLABEL")) {
			g_autofree char *t = vprop_text(l);
			return apple_label(t);
		}
	}
	return NULL;
}

void vcard_set_label(VCard *c, VProp *p, const char *label)
{
	if (p->group) {
		if (!group_used(c, p->group, p))
			drop_group_labels(c, p->group);
		g_clear_pointer(&p->group, g_free);
	}
	if (!label || !*label)
		return;
	for (int n = 1;; n++) {
		g_autofree char *g = g_strdup_printf("item%d", n);
		gboolean taken = FALSE;
		for (guint i = 0; i < c->props->len && !taken; i++) {
			VProp *q = c->props->pdata[i];
			taken = q->group && !g_ascii_strcasecmp(q->group, g);
		}
		if (taken)
			continue;
		p->group = g_strdup(g);
		VProp *l = vprop_new("X-ABLabel", NULL);
		g_free(l->name);
		l->name = g_strdup("X-ABLabel");
		l->group = g_strdup(g);
		vprop_set_text(l, label);
		vcard_add(c, l);
		return;
	}
}
