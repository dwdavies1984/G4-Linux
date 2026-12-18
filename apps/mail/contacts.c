/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Addresses from Contacts: ~/.local/share/g4linux/contacts holds a folder per address
 * book with a .vcf file per person (the vdir layout apps/dav keeps in step with
 * CardDAV). Mail only reads each card's name (FN) and email addresses (EMAIL), for
 * completing addresses as you type; Contacts owns the cards. */
#include "mail.h"

/* vCard values escape \, \; \n */
static char *unescape(const char *v)
{
	GString *s = g_string_new(NULL);
	for (const char *p = v; *p; p++) {
		if (*p == '\\' && p[1]) {
			p++;
			g_string_append_c(s, *p == 'n' || *p == 'N' ? ' ' : *p);
		} else {
			g_string_append_c(s, *p);
		}
	}
	return g_strstrip(g_string_free(s, FALSE));
}

static void read_card(const char *path, GPtrArray *out, GHashTable *seen)
{
	char *data = NULL;
	gsize n = 0;
	if (!g_file_get_contents(path, &data, &n, NULL) || n > 512 * 1024) {
		g_free(data);
		return;
	}
	/* unfold: a line starting with a space or tab continues the one before */
	GString *u = g_string_sized_new(n);
	for (gsize i = 0; i < n; i++) {
		if (data[i] == '\r')
			continue;
		if (data[i] == '\n' && i + 1 < n && (data[i + 1] == ' ' || data[i + 1] == '\t')) {
			i++;
			continue;
		}
		g_string_append_c(u, data[i]);
	}
	g_free(data);
	char *fn = NULL;
	GPtrArray *emails = g_ptr_array_new_with_free_func(g_free);
	gchar **lines = g_strsplit(u->str, "\n", -1);
	for (int i = 0; lines[i]; i++) {
		char *l = lines[i];
		char *colon = strchr(l, ':');
		if (!colon)
			continue;
		/* the property's name, without parameters or a group ("item1.EMAIL;TYPE=home:...") */
		char *pname = g_strndup(l, strcspn(l, ";:"));
		char *dot = strrchr(pname, '.');
		const char *name = dot ? dot + 1 : pname;
		gboolean is_fn = !g_ascii_strcasecmp(name, "FN"), is_email = !g_ascii_strcasecmp(name, "EMAIL");
		g_free(pname);
		if (is_fn && !fn)
			fn = unescape(colon + 1);
		else if (is_email && emails->len < 20) {
			char *e = unescape(colon + 1);
			if (g_str_has_prefix(e, "mailto:"))
				memmove(e, e + 7, strlen(e + 7) + 1);
			if (addr_valid(e))
				g_ptr_array_add(emails, e);
			else
				g_free(e);
		}
	}
	g_strfreev(lines);
	g_string_free(u, TRUE);
	for (guint i = 0; i < emails->len; i++) {
		char *k = g_ascii_strdown(emails->pdata[i], -1);
		if (g_hash_table_contains(seen, k)) {
			g_free(k);
			continue;
		}
		g_hash_table_add(seen, k);
		Addr a = {fn && *fn && g_utf8_validate(fn, -1, NULL) ? fn : NULL, emails->pdata[i]};
		g_ptr_array_add(out, addr_format(&a));
	}
	g_ptr_array_free(emails, TRUE);
	g_free(fn);
}

GPtrArray *contacts_addresses(void)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	char *root = g_build_filename(g_get_user_data_dir(), "g4linux", "contacts", NULL);
	GDir *books = g_dir_open(root, 0, NULL);
	const char *b;
	while (books && (b = g_dir_read_name(books)) && out->len < 20000) {
		char *bp = g_build_filename(root, b, NULL);
		GDir *cards = g_dir_open(bp, 0, NULL);
		const char *c;
		while (cards && (c = g_dir_read_name(cards))) {
			if (!g_str_has_suffix(c, ".vcf"))
				continue;
			char *cp = g_build_filename(bp, c, NULL);
			read_card(cp, out, seen);
			g_free(cp);
		}
		if (cards)
			g_dir_close(cards);
		g_free(bp);
	}
	if (books)
		g_dir_close(books);
	g_free(root);
	g_hash_table_unref(seen);
	return out;
}
