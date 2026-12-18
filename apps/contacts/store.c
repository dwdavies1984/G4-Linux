/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The address books and their cards, under ~/.local/share/g4linux/contacts: a folder
 * per address book, a .vcf file per card. Groups are cards too, as Apple's and the
 * vCard 4.0 standard make them: X-ADDRESSBOOKSERVER-KIND:group (or KIND:group) with
 * a line naming each member by UID. */
#include "contacts.h"

#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <glib/gstdio.h>

GPtrArray *books;
int sort_by_first;
int first_name_last;
static char *root_dir;

static const char *const phone_labels[] = {"mobile", "iPhone", "home", "work", "main", "home fax", "work fax", "pager", "other", NULL};
static const char *const email_labels[] = {"home", "work", "other", NULL};
static const char *const address_labels[] = {"home", "work", "other", NULL};
static const char *const url_labels[] = {"home page", "home", "work", "other", NULL};

const char *const *field_labels(FieldKind k)
{
	switch (k) {
	case F_PHONE: return phone_labels;
	case F_EMAIL: return email_labels;
	case F_ADDRESS: return address_labels;
	default: return url_labels;
	}
}

void field_free(Field *f)
{
	if (!f)
		return;
	g_free(f->label);
	g_free(f->value);
	for (int i = 0; i < 7; i++)
		g_free(f->parts[i]);
	g_free(f);
}

Field *field_new(const char *label, const char *value)
{
	Field *f = g_new0(Field, 1);
	f->label = g_strdup(label ? label : "other");
	f->value = g_strdup(value ? value : "");
	return f;
}

static void contact_clear(Contact *c)
{
	g_clear_pointer(&c->uid, g_free);
	g_clear_pointer(&c->first, g_free);
	g_clear_pointer(&c->last, g_free);
	g_clear_pointer(&c->middle, g_free);
	g_clear_pointer(&c->prefix, g_free);
	g_clear_pointer(&c->suffix, g_free);
	g_clear_pointer(&c->nickname, g_free);
	g_clear_pointer(&c->org, g_free);
	g_clear_pointer(&c->dept, g_free);
	g_clear_pointer(&c->job, g_free);
	g_clear_pointer(&c->note, g_free);
	g_clear_pointer(&c->bday, g_free);
	g_clear_pointer(&c->group_name, g_free);
	g_clear_pointer(&c->sort_key, g_free);
	g_clear_pointer(&c->hay, g_free);
	g_clear_pointer(&c->display, g_free);
	g_clear_pointer(&c->members, g_ptr_array_unref);
	for (int k = 0; k < F_KINDS; k++)
		g_clear_pointer(&c->fields[k], g_ptr_array_unref);
	c->company = c->group = FALSE;
}

static void contact_free(Contact *c)
{
	if (!c)
		return;
	card_forget(c);
	contact_clear(c);
	vcard_free(c->card);
	g_clear_object(&c->photo);
	g_free(c->file);
	g_free(c);
}

static void book_free(Book *b)
{
	if (!b)
		return;
	g_ptr_array_unref(b->cards);
	g_free(b->dir);
	g_free(b->id);
	g_free(b->name);
	g_free(b->account);
	g_free(b);
}

gboolean book_writable(Book *b)
{
	return b && !b->readonly;
}

/* ---- From the vCard ---- */

static char *nonempty(char *s)
{
	if (s && !*g_strstrip(s)) {
		g_free(s);
		return NULL;
	}
	return s;
}

static char *part(char **parts, int i)
{
	int n = parts ? (int)g_strv_length(parts) : 0;
	return i < n ? nonempty(g_strdup(parts[i])) : NULL;
}

static char *tel_label(VCard *card, VProp *p)
{
	char *l = vcard_label(card, p);
	if (l)
		return l;
	gboolean fax = vprop_has_type(p, "FAX");
	if (vprop_has_type(p, "IPHONE"))
		return g_strdup("iPhone");
	if (vprop_has_type(p, "CELL") || vprop_has_type(p, "MOBILE"))
		return g_strdup("mobile");
	if (vprop_has_type(p, "MAIN"))
		return g_strdup("main");
	if (vprop_has_type(p, "PAGER"))
		return g_strdup("pager");
	if (vprop_has_type(p, "HOME"))
		return g_strdup(fax ? "home fax" : "home");
	if (vprop_has_type(p, "WORK"))
		return g_strdup(fax ? "work fax" : "work");
	return g_strdup(fax ? "fax" : "other");
}

static char *plain_label(VCard *card, VProp *p, const char *fallback)
{
	char *l = vcard_label(card, p);
	if (l)
		return l;
	if (vprop_has_type(p, "HOME"))
		return g_strdup("home");
	if (vprop_has_type(p, "WORK"))
		return g_strdup("work");
	return g_strdup(fallback);
}

/* BDAY as YYYY-MM-DD, or --MM-DD without a year. */
static char *tidy_bday(VProp *p)
{
	g_autofree char *v = vprop_text(p);
	gboolean no_year = g_str_has_prefix(v, "--") ||
			   (vprop_param(p, "X-APPLE-OMIT-YEAR") != NULL);
	char d[16];
	int n = 0;
	for (const char *s = v; *s && *s != 'T' && n < 15; s++)
		if (g_ascii_isdigit(*s))
			d[n++] = *s;
	d[n] = 0;
	if (n == 8 && !no_year)
		return g_strdup_printf("%.4s-%.2s-%.2s", d, d + 4, d + 6);
	if (n == 8)
		return g_strdup_printf("--%.2s-%.2s", d + 4, d + 6);
	if (n == 4)
		return g_strdup_printf("--%.2s-%.2s", d, d + 2);
	return NULL;
}

static void append_hay(GString *h, const char *s)
{
	if (!s)
		return;
	g_autofree char *f = g_utf8_casefold(s, -1);
	g_string_append(h, f);
	g_string_append_c(h, '\n');
}

static void make_keys(Contact *c)
{
	g_free(c->display);
	g_free(c->sort_key);
	g_free(c->hay);
	if (c->group) {
		c->display = g_strdup(c->group_name ? c->group_name : "Group");
	} else if (c->company && c->org) {
		c->display = g_strdup(c->org);
	} else if (c->first || c->last) {
		c->display = first_name_last ? g_strstrip(g_strdup_printf("%s %s", c->last ? c->last : "", c->first ? c->first : ""))
					     : g_strstrip(g_strdup_printf("%s %s", c->first ? c->first : "", c->last ? c->last : ""));
	} else {
		g_autofree char *fn = vcard_text(c->card, "FN");
		Field *em = c->fields[F_EMAIL]->len ? c->fields[F_EMAIL]->pdata[0] : NULL;
		c->display = g_strdup(fn ? fn : c->org ? c->org : em ? em->value : "No Name");
	}
	g_autofree char *key = c->company || c->group || !(c->first || c->last) ? g_strdup(c->display) :
		sort_by_first ? g_strdup_printf("%s %s", c->first ? c->first : "", c->last ? c->last : "")
			      : g_strdup_printf("%s %s", c->last ? c->last : "", c->first ? c->first : "");
	g_autofree char *fold = g_utf8_casefold(g_strstrip(key), -1);
	c->sort_key = g_utf8_collate_key(fold, -1);
	GString *h = g_string_new("");
	append_hay(h, c->display);
	append_hay(h, c->first);
	append_hay(h, c->last);
	append_hay(h, c->nickname);
	append_hay(h, c->org);
	append_hay(h, c->job);
	append_hay(h, c->note);
	for (int k = 0; k < F_KINDS; k++)
		for (guint i = 0; i < c->fields[k]->len; i++) {
			Field *f = c->fields[k]->pdata[i];
			append_hay(h, f->value);
			for (int p = 0; p < 7; p++)
				append_hay(h, f->parts[p]);
		}
	c->hay = g_string_free(h, FALSE);
}

void contact_refresh(Contact *c)
{
	VCard *v = c->card;
	contact_clear(c);
	for (int k = 0; k < F_KINDS; k++)
		c->fields[k] = g_ptr_array_new_with_free_func((GDestroyNotify)field_free);
	c->members = g_ptr_array_new_with_free_func(g_free);
	c->uid = vcard_text(v, "UID");
	if (!c->uid)
		c->uid = g_strdup(c->file);
	VProp *n = vcard_get(v, "N");
	if (n) {
		g_auto(GStrv) parts = vprop_parts(n);
		c->last = part(parts, 0);
		c->first = part(parts, 1);
		c->middle = part(parts, 2);
		c->prefix = part(parts, 3);
		c->suffix = part(parts, 4);
	}
	VProp *org = vcard_get(v, "ORG");
	if (org) {
		g_auto(GStrv) parts = vprop_parts(org);
		c->org = part(parts, 0);
		c->dept = part(parts, 1);
	}
	c->job = vcard_text(v, "TITLE");
	c->note = vcard_text(v, "NOTE");
	c->nickname = vcard_text(v, "NICKNAME");
	VProp *bd = vcard_get(v, "BDAY");
	c->bday = bd ? tidy_bday(bd) : NULL;
	g_autofree char *showas = vcard_text(v, "X-ABSHOWAS");
	g_autofree char *kind = vcard_text(v, "KIND");
	g_autofree char *xkind = vcard_text(v, "X-ADDRESSBOOKSERVER-KIND");
	c->company = (showas && !g_ascii_strcasecmp(showas, "COMPANY")) || (kind && !g_ascii_strcasecmp(kind, "org"));
	c->group = (kind && !g_ascii_strcasecmp(kind, "group")) || (xkind && !g_ascii_strcasecmp(xkind, "group"));
	if (c->group) {
		c->group_name = vcard_text(v, "FN");
		if (!c->group_name && n)
			c->group_name = g_strdup(c->last);
	}
	for (guint i = 0; i < v->props->len; i++) {
		VProp *p = v->props->pdata[i];
		if (!strcmp(p->name, "TEL")) {
			g_autofree char *t = vprop_text(p);
			if (g_str_has_prefix(t, "tel:"))
				memmove(t, t + 4, strlen(t + 4) + 1);
			Field *f = field_new(NULL, t);
			g_free(f->label);
			f->label = tel_label(v, p);
			g_ptr_array_add(c->fields[F_PHONE], f);
		} else if (!strcmp(p->name, "EMAIL")) {
			g_autofree char *t = vprop_text(p);
			Field *f = field_new(NULL, t);
			g_free(f->label);
			f->label = plain_label(v, p, "other");
			g_ptr_array_add(c->fields[F_EMAIL], f);
		} else if (!strcmp(p->name, "ADR")) {
			Field *f = field_new(NULL, NULL);
			g_free(f->label);
			f->label = plain_label(v, p, "other");
			g_auto(GStrv) parts = vprop_parts(p);
			for (int k = 0; k < 7; k++)
				f->parts[k] = part(parts, k);
			g_ptr_array_add(c->fields[F_ADDRESS], f);
		} else if (!strcmp(p->name, "URL")) {
			g_autofree char *t = vprop_text(p);
			Field *f = field_new(NULL, t);
			g_free(f->label);
			f->label = plain_label(v, p, "home page");
			g_ptr_array_add(c->fields[F_URL], f);
		} else if (c->group && (!strcmp(p->name, "MEMBER") || !strcmp(p->name, "X-ADDRESSBOOKSERVER-MEMBER"))) {
			g_autofree char *t = vprop_text(p);
			const char *u = g_str_has_prefix(t, "urn:uuid:") ? t + 9 : t;
			g_ptr_array_add(c->members, g_strdup(u));
		}
	}
	make_keys(c);
	g_clear_object(&c->photo);
	c->photo_tried = FALSE;
}

/* ---- Reading the folders ---- */

static Contact *read_card(Book *b, const char *file)
{
	g_autofree char *path = g_build_filename(b->dir, file, NULL);
	GStatBuf st;
	if (g_stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 8 * 1024 * 1024)
		return NULL;
	g_autofree char *text = NULL;
	if (!g_file_get_contents(path, &text, NULL, NULL))
		return NULL;
	g_autoptr(GPtrArray) cards = vcard_parse(text);
	if (!cards->len)
		return NULL;
	Contact *c = g_new0(Contact, 1);
	c->book = b;
	c->file = g_strdup(file);
	c->card = g_steal_pointer(&cards->pdata[0]);
	c->mtime = (gint64)st.st_mtim.tv_sec * 1000000 + st.st_mtim.tv_nsec / 1000;
	c->size = st.st_size;
	contact_refresh(c);
	return c;
}

static Book *book_from(VdirInfo *i)
{
	Book *b = g_new0(Book, 1);
	b->dir = g_strdup(i->dir);
	b->id = g_path_get_basename(i->dir);
	b->name = g_strdup(i->name);
	b->account = g_strdup(i->account);
	b->readonly = i->readonly;
	b->cards = g_ptr_array_new_with_free_func((GDestroyNotify)contact_free);
	return b;
}

void store_reload_book(Book *b)
{
	VdirInfo *i = vdir_info(b->dir);
	g_free(b->name);
	b->name = g_strdup(i->name);
	b->readonly = i->readonly;
	vdir_info_free(i);
	g_autoptr(GHashTable) have = g_hash_table_new(g_str_hash, g_str_equal);
	for (guint k = 0; k < b->cards->len; k++)
		g_hash_table_insert(have, ((Contact *)b->cards->pdata[k])->file, b->cards->pdata[k]);
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GDir *d = g_dir_open(b->dir, 0, NULL);
	const char *name;
	while (d && (name = g_dir_read_name(d))) {
		if (name[0] == '.' || !g_str_has_suffix(name, ".vcf"))
			continue;
		g_hash_table_add(seen, g_strdup(name));
		Contact *old = g_hash_table_lookup(have, name);
		if (old) {
			g_autofree char *path = g_build_filename(b->dir, name, NULL);
			GStatBuf st;
			if (g_stat(path, &st) == 0 && (gint64)st.st_mtim.tv_sec * 1000000 + st.st_mtim.tv_nsec / 1000 == old->mtime &&
			    st.st_size == old->size)
				continue;
			g_ptr_array_remove(b->cards, old);
		}
		Contact *c = read_card(b, name);
		if (c)
			g_ptr_array_add(b->cards, c);
	}
	if (d)
		g_dir_close(d);
	for (guint k = 0; k < b->cards->len; k++)
		if (!g_hash_table_contains(seen, ((Contact *)b->cards->pdata[k])->file))
			g_ptr_array_remove_index(b->cards, k--);
}

static int account_rank(const char *id)
{
	g_autoptr(GPtrArray) accs = accounts_load();
	for (guint i = 0; id && i < accs->len; i++)
		if (!strcmp(((Account *)accs->pdata[i])->id, id))
			return (int)i;
	return id ? 900 : 1000;
}

static gint book_order(gconstpointer a, gconstpointer b)
{
	const Book *x = *(Book *const *)a, *y = *(Book *const *)b;
	int rx = account_rank(x->account), ry = account_rank(y->account);
	if (rx != ry)
		return rx - ry;
	return g_utf8_collate(x->name, y->name);
}

void store_init(void)
{
	root_dir = vdir_root(DAV_CARDDAV);
	g_mkdir_with_parents(root_dir, 0700);
	g_autofree char *marker = g_build_filename(root_dir, ".g4contacts-started", NULL);
	if (!g_file_test(marker, G_FILE_TEST_EXISTS)) {
		g_autoptr(GPtrArray) have = vdir_list(root_dir);
		if (!have->len)
			g_free(vdir_create(root_dir, NULL, "Contacts", NULL, NULL));
		g_file_set_contents(marker, "", 0, NULL);
	}
	books = g_ptr_array_new_with_free_func((GDestroyNotify)book_free);
}

void store_load(void)
{
	g_ptr_array_set_size(books, 0);
	g_autoptr(GPtrArray) list = vdir_list(root_dir);
	for (guint i = 0; i < list->len; i++) {
		Book *b = book_from(list->pdata[i]);
		store_reload_book(b);
		g_ptr_array_add(books, b);
	}
	g_ptr_array_sort(books, book_order);
}

void store_rescan(void)
{
	g_autoptr(GPtrArray) list = vdir_list(root_dir);
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	for (guint i = 0; i < list->len; i++) {
		VdirInfo *info = list->pdata[i];
		g_hash_table_add(seen, info->dir);
		Book *b = store_book_for_dir(info->dir);
		if (!b) {
			b = book_from(info);
			g_ptr_array_add(books, b);
		}
		g_free(b->account);
		b->account = g_strdup(info->account);
		store_reload_book(b);
	}
	for (guint i = 0; i < books->len; i++)
		if (!g_hash_table_contains(seen, ((Book *)books->pdata[i])->dir))
			g_ptr_array_remove_index(books, i--);
	g_ptr_array_sort(books, book_order);
}

Book *store_book_for_dir(const char *dir)
{
	for (guint i = 0; books && i < books->len; i++)
		if (!strcmp(((Book *)books->pdata[i])->dir, dir))
			return books->pdata[i];
	return NULL;
}

Book *store_default_book(void)
{
	for (guint i = 0; books && i < books->len; i++)
		if (book_writable(books->pdata[i]))
			return books->pdata[i];
	return NULL;
}

Contact *contact_find(const char *uid)
{
	for (guint i = 0; uid && books && i < books->len; i++) {
		Book *b = books->pdata[i];
		for (guint k = 0; k < b->cards->len; k++) {
			Contact *c = b->cards->pdata[k];
			if (c->uid && !strcmp(c->uid, uid))
				return c;
		}
	}
	return NULL;
}

/* ---- Lists ---- */

static gint by_sort_key(gconstpointer a, gconstpointer b)
{
	const Contact *x = *(Contact *const *)a, *y = *(Contact *const *)b;
	return strcmp(x->sort_key, y->sort_key);
}

static gboolean matches(Contact *c, char **words)
{
	for (int i = 0; words && words[i]; i++)
		if (*words[i] && !strstr(c->hay, words[i]))
			return FALSE;
	return TRUE;
}

gboolean group_has(Contact *g, Contact *c)
{
	for (guint i = 0; g && i < g->members->len; i++)
		if (!strcmp(g->members->pdata[i], c->uid))
			return TRUE;
	return FALSE;
}

GPtrArray *store_people(Book *b, Contact *group, const char *words)
{
	GPtrArray *out = g_ptr_array_new();
	g_autofree char *fold = words ? g_utf8_casefold(words, -1) : NULL;
	g_auto(GStrv) w = fold ? g_strsplit_set(g_strstrip(fold), " \t", -1) : NULL;
	for (guint i = 0; i < books->len; i++) {
		Book *bk = books->pdata[i];
		if (b && bk != b)
			continue;
		if (group && group->book != bk)
			continue;
		for (guint k = 0; k < bk->cards->len; k++) {
			Contact *c = bk->cards->pdata[k];
			if (c->group || (group && !group_has(group, c)) || !matches(c, w))
				continue;
			g_ptr_array_add(out, c);
		}
	}
	g_ptr_array_sort(out, by_sort_key);
	return out;
}

GPtrArray *store_groups(Book *b)
{
	GPtrArray *out = g_ptr_array_new();
	for (guint k = 0; k < b->cards->len; k++) {
		Contact *c = b->cards->pdata[k];
		if (c->group)
			g_ptr_array_add(out, c);
	}
	g_ptr_array_sort(out, by_sort_key);
	return out;
}

/* ---- Writing ---- */

static gboolean is_v4(Contact *c)
{
	return c->card->version && !strcmp(c->card->version, "4.0");
}

static void set_text(VCard *v, const char *name, const char *text)
{
	vcard_remove(v, name);
	if (text && *text) {
		VProp *p = vprop_new(name, NULL);
		vprop_set_text(p, text);
		vcard_add(v, p);
	}
}

static void set_parts(VCard *v, const char *name, const char *const *parts, int n, gboolean keep_empty)
{
	VProp *old = vcard_get(v, name);
	gboolean any = FALSE;
	for (int i = 0; i < n; i++)
		any |= parts[i] && *parts[i];
	if (!any && !keep_empty) {
		vcard_remove(v, name);
		return;
	}
	VProp *p = old ? old : vprop_new(name, NULL);
	vprop_set_parts(p, parts, n);
	if (!old)
		vcard_add(v, p);
}

static gboolean standard(const char *label, const char *const *list)
{
	for (int i = 0; list[i]; i++)
		if (!g_ascii_strcasecmp(label, list[i]))
			return TRUE;
	return FALSE;
}

static void write_fields(Contact *c)
{
	VCard *v = c->card;
	static const char *const names[F_KINDS] = {"TEL", "EMAIL", "ADR", "URL"};
	for (int k = 0; k < F_KINDS; k++) {
		vcard_remove(v, names[k]);
		for (guint i = 0; i < c->fields[k]->len; i++) {
			Field *f = c->fields[k]->pdata[i];
			VProp *p = vprop_new(names[k], NULL);
			if (k == F_ADDRESS) {
				gboolean any = FALSE;
				for (int q = 0; q < 7; q++)
					any |= f->parts[q] && *f->parts[q];
				if (!any) {
					vprop_free(p);
					continue;
				}
				vprop_set_parts(p, (const char *const *)f->parts, 7);
			} else {
				if (!f->value || !*g_strstrip(f->value)) {
					vprop_free(p);
					continue;
				}
				vprop_set_text(p, f->value);
			}
			const char *l = f->label ? f->label : "other";
			if (k == F_EMAIL && !is_v4(c))
				vprop_add_type(p, "INTERNET");
			if (k == F_PHONE) {
				if (!strcmp(l, "mobile")) vprop_add_type(p, "CELL");
				else if (!strcmp(l, "iPhone")) { vprop_add_type(p, "IPHONE"); vprop_add_type(p, "CELL"); }
				else if (!strcmp(l, "home")) vprop_add_type(p, "HOME");
				else if (!strcmp(l, "work")) vprop_add_type(p, "WORK");
				else if (!strcmp(l, "main")) vprop_add_type(p, "MAIN");
				else if (!strcmp(l, "home fax")) { vprop_add_type(p, "HOME"); vprop_add_type(p, "FAX"); }
				else if (!strcmp(l, "work fax")) { vprop_add_type(p, "WORK"); vprop_add_type(p, "FAX"); }
				else if (!strcmp(l, "pager")) vprop_add_type(p, "PAGER");
				else if (!strcmp(l, "other")) vprop_add_type(p, "OTHER");
				if (k == F_PHONE && strcmp(l, "pager") && !strstr(l, "fax"))
					vprop_add_type(p, "VOICE");
			} else if (!strcmp(l, "home") || !strcmp(l, "work")) {
				vprop_add_type(p, !strcmp(l, "home") ? "HOME" : "WORK");
			}
			if (i == 0 && c->fields[k]->len > 1)
				g_ptr_array_add(p->params, g_strdup(is_v4(c) ? "PREF=1" : "TYPE=pref"));
			vcard_add(v, p);
			/* Labels of the person's own, and "home page", as Apple writes them. */
			if (!strcmp(l, "home page"))
				vcard_set_label(v, p, "_$!<HomePage>!$_");
			else if (!strcmp(l, "other") && k != F_PHONE)
				vcard_set_label(v, p, "_$!<Other>!$_");
			else if (!standard(l, field_labels(k)))
				vcard_set_label(v, p, l);
		}
	}
}

gboolean contact_save(Contact *c, GError **err)
{
	if (!book_writable(c->book)) {
		g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_PERM, "“%s” can't be changed.", c->book->name);
		return FALSE;
	}
	VCard *v = c->card;
	if (!vcard_get(v, "UID")) {
		VProp *p = vprop_new("UID", c->uid);
		vcard_add(v, p);
	}
	if (c->group) {
		set_text(v, "FN", c->group_name ? c->group_name : "Group");
		const char *n[5] = {c->group_name ? c->group_name : "Group", "", "", "", ""};
		set_parts(v, "N", n, 5, TRUE);
		vcard_remove(v, "MEMBER");
		vcard_remove(v, "X-ADDRESSBOOKSERVER-MEMBER");
		for (guint i = 0; i < c->members->len; i++) {
			g_autofree char *urn = g_strconcat("urn:uuid:", (char *)c->members->pdata[i], NULL);
			vcard_add(v, vprop_new(is_v4(c) ? "MEMBER" : "X-ADDRESSBOOKSERVER-MEMBER", urn));
		}
	} else {
		const char *n[5] = {c->last, c->first, c->middle, c->prefix, c->suffix};
		set_parts(v, "N", n, 5, TRUE);
		g_autofree char *fn = c->company && c->org ? g_strdup(c->org)
				     : g_strstrip(g_strdup_printf("%s%s%s%s%s", c->prefix ? c->prefix : "", c->prefix ? " " : "",
								  c->first ? c->first : "", c->first && c->last ? " " : "",
								  c->last ? c->last : ""));
		set_text(v, "FN", *fn ? fn : c->org ? c->org : "");
		if (!vcard_get(v, "FN"))
			vcard_add(v, vprop_new("FN", ""));
		const char *org[2] = {c->org, c->dept};
		set_parts(v, "ORG", org, c->dept ? 2 : 1, FALSE);
		set_text(v, "TITLE", c->job);
		set_text(v, "NOTE", c->note);
		set_text(v, "NICKNAME", c->nickname);
		vcard_remove(v, "BDAY");
		if (c->bday && *c->bday) {
			if (g_str_has_prefix(c->bday, "--") && !is_v4(c)) {
				/* 3.0 has no birthday without a year: Apple's way. */
				g_autofree char *val = g_strdup_printf("1604%s", c->bday + 1);
				VProp *p = vprop_new("BDAY", val);
				g_ptr_array_add(p->params, g_strdup("X-APPLE-OMIT-YEAR=1604"));
				vcard_add(v, p);
			} else {
				vcard_add(v, vprop_new("BDAY", c->bday));
			}
		}
		if (is_v4(c)) {
			set_text(v, "KIND", c->company ? "org" : NULL);
		} else {
			set_text(v, "X-ABShowAs", c->company ? "COMPANY" : NULL);
			VProp *p = vcard_get(v, "X-ABSHOWAS");
			if (p) {
				g_free(p->name);
				p->name = g_strdup("X-ABShowAs");
			}
		}
		write_fields(c);
	}
	g_autoptr(GDateTime) now = g_date_time_new_now_utc();
	g_autofree char *rev = g_date_time_format(now, "%Y%m%dT%H%M%SZ");
	set_text(c->card, "REV", rev);
	g_autofree char *text = vcard_write(v);
	g_autofree char *path = g_build_filename(c->book->dir, c->file, NULL);
	if (!vdir_write(path, text, strlen(text), err))
		return FALSE;
	GStatBuf st;
	if (g_stat(path, &st) == 0) {
		c->mtime = (gint64)st.st_mtim.tv_sec * 1000000 + st.st_mtim.tv_nsec / 1000;
		c->size = st.st_size;
	}
	contact_refresh(c);
	return TRUE;
}

static Contact *new_card(Book *b, const char *version)
{
	Contact *c = g_new0(Contact, 1);
	c->book = b;
	c->card = vcard_new(version);
	g_autofree char *uuid = g_uuid_string_random();
	g_autofree char *uid = g_ascii_strup(uuid, -1);
	vcard_add(c->card, vprop_new("PRODID", "-//G4 Linux//Contacts " CONTACTS_VERSION "//EN"));
	vcard_add(c->card, vprop_new("UID", uid));
	c->file = vdir_item_name(uid, ".vcf");
	contact_refresh(c);
	return c;
}

Contact *contact_new(Book *b, gboolean company)
{
	if (!book_writable(b))
		return NULL;
	Contact *c = new_card(b, "3.0");
	c->company = company;
	if (company)
		c->org = g_strdup("Company");
	else {
		c->first = g_strdup("");
		c->last = g_strdup("");
	}
	GError *err = NULL;
	if (!contact_save(c, &err)) {
		g_printerr("g4-contacts: %s\n", err->message);
		g_error_free(err);
		contact_free(c);
		return NULL;
	}
	g_ptr_array_add(b->cards, c);
	return c;
}

Contact *group_new(Book *b, const char *name)
{
	if (!book_writable(b))
		return NULL;
	Contact *c = new_card(b, "3.0");
	vcard_add(c->card, vprop_new("X-ADDRESSBOOKSERVER-KIND", "group"));
	contact_refresh(c);
	g_free(c->group_name);
	c->group_name = g_strdup(name);
	GError *err = NULL;
	if (!contact_save(c, &err)) {
		g_printerr("g4-contacts: %s\n", err->message);
		g_error_free(err);
		contact_free(c);
		return NULL;
	}
	g_ptr_array_add(b->cards, c);
	return c;
}

gboolean contact_delete(Contact *c, GError **err)
{
	Book *b = c->book;
	g_autofree char *path = g_build_filename(b->dir, c->file, NULL);
	if (g_unlink(path) != 0 && errno != ENOENT) {
		g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno), "Couldn't delete the card: %s", g_strerror(errno));
		return FALSE;
	}
	/* Out of every group in the book, too. */
	g_autofree char *uid = g_strdup(c->uid);
	g_ptr_array_remove(b->cards, c);
	for (guint i = 0; i < b->cards->len; i++) {
		Contact *g = b->cards->pdata[i];
		if (!g->group)
			continue;
		for (guint k = 0; k < g->members->len; k++)
			if (!strcmp(g->members->pdata[k], uid)) {
				g_ptr_array_remove_index(g->members, k);
				contact_save(g, NULL);
				break;
			}
	}
	return TRUE;
}

void group_add(Contact *g, Contact *c)
{
	if (!g->group || c->book != g->book || group_has(g, c))
		return;
	g_ptr_array_add(g->members, g_strdup(c->uid));
	contact_save(g, NULL);
}

void group_remove(Contact *g, Contact *c)
{
	for (guint k = 0; g->group && k < g->members->len; k++)
		if (!strcmp(g->members->pdata[k], c->uid)) {
			g_ptr_array_remove_index(g->members, k);
			contact_save(g, NULL);
			return;
		}
}

/* ---- Pictures ---- */

GdkPixbuf *contact_photo(Contact *c, int size)
{
	if (!c->photo_tried) {
		c->photo_tried = TRUE;
		VProp *p = vcard_get(c->card, "PHOTO");
		if (p && p->value && *p->value) {
			const char *data = p->value;
			gboolean b64 = vprop_param(p, "ENCODING") != NULL;
			for (guint i = 0; i < p->params->len; i++)
				b64 |= !g_ascii_strcasecmp(p->params->pdata[i], "BASE64");
			if (g_str_has_prefix(data, "data:")) {
				const char *comma = strchr(data, ',');
				b64 = comma && strstr(data, ";base64");
				data = comma ? comma + 1 : data;
			}
			/* (A picture at a web address isn't fetched: Contacts doesn't reach out.) */
			if (b64) {
				gsize len = 0;
				guchar *bytes = g_base64_decode(data, &len);
				GdkPixbufLoader *l = gdk_pixbuf_loader_new();
				if (len && gdk_pixbuf_loader_write(l, bytes, len, NULL) && gdk_pixbuf_loader_close(l, NULL)) {
					GdkPixbuf *pb = gdk_pixbuf_loader_get_pixbuf(l);
					if (pb)
						c->photo = g_object_ref(pb);
				} else {
					gdk_pixbuf_loader_close(l, NULL);
				}
				g_object_unref(l);
				g_free(bytes);
			}
		}
	}
	if (!c->photo)
		return NULL;
	int w = gdk_pixbuf_get_width(c->photo), h = gdk_pixbuf_get_height(c->photo), s = MIN(w, h);
	GdkPixbuf *sq = gdk_pixbuf_new_subpixbuf(c->photo, (w - s) / 2, (h - s) / 2, s, s);
	GdkPixbuf *out = gdk_pixbuf_scale_simple(sq, size, size, GDK_INTERP_BILINEAR);
	g_object_unref(sq);
	return out;
}

gboolean contact_set_photo(Contact *c, const char *path, GError **err)
{
	GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(path, 512, 512, TRUE, err);
	if (!pb)
		return FALSE;
	GdkPixbuf *rot = gdk_pixbuf_apply_embedded_orientation(pb);
	g_object_unref(pb);
	int w = gdk_pixbuf_get_width(rot), h = gdk_pixbuf_get_height(rot), s = MIN(w, h);
	GdkPixbuf *sq = gdk_pixbuf_new_subpixbuf(rot, (w - s) / 2, (h - s) / 2, s, s);
	GdkPixbuf *small = gdk_pixbuf_scale_simple(sq, 256, 256, GDK_INTERP_HYPER);
	g_object_unref(sq);
	g_object_unref(rot);
	gchar *buf = NULL;
	gsize len = 0;
	gboolean ok = gdk_pixbuf_save_to_buffer(small, &buf, &len, "jpeg", err, "quality", "85", NULL);
	g_object_unref(small);
	if (!ok)
		return FALSE;
	g_autofree char *b64 = g_base64_encode((guchar *)buf, len);
	g_free(buf);
	vcard_remove(c->card, "PHOTO");
	VProp *p;
	if (is_v4(c)) {
		g_autofree char *uri = g_strconcat("data:image/jpeg;base64,", b64, NULL);
		p = vprop_new("PHOTO", uri);
	} else {
		p = vprop_new("PHOTO", b64);
		g_ptr_array_add(p->params, g_strdup("ENCODING=b"));
		g_ptr_array_add(p->params, g_strdup("TYPE=JPEG"));
	}
	vcard_add(c->card, p);
	g_clear_object(&c->photo);
	c->photo_tried = FALSE;
	return TRUE;
}

void contact_clear_photo(Contact *c)
{
	vcard_remove(c->card, "PHOTO");
	g_clear_object(&c->photo);
	c->photo_tried = FALSE;
}

char *contact_initials(Contact *c)
{
	GString *s = g_string_new("");
	const char *a = c->company ? c->org : c->first, *b = c->company ? NULL : c->last;
	if (!a && !b)
		a = c->display;
	if (a && *a)
		g_string_append_unichar(s, g_unichar_toupper(g_utf8_get_char(a)));
	if (b && *b)
		g_string_append_unichar(s, g_unichar_toupper(g_utf8_get_char(b)));
	return g_string_free(s, FALSE);
}

/* ---- Files in and out ---- */

int import_vcf(const char *path, Book *into, GError **err)
{
	if (!book_writable(into)) {
		g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_PERM, "“%s” can't be changed.", into ? into->name : "");
		return -1;
	}
	g_autofree char *text = NULL;
	gsize len;
	if (!g_file_get_contents(path, &text, &len, err))
		return -1;
	if (!g_utf8_validate(text, (gssize)len, NULL)) {
		char *conv = g_convert(text, (gssize)len, "UTF-8", "WINDOWS-1252", NULL, NULL, NULL);
		g_free(text);
		text = conv;
	}
	g_autoptr(GPtrArray) cards = vcard_parse(text);
	if (!cards->len) {
		g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "There are no cards (vCards) in the file.");
		return -1;
	}
	int n = 0;
	for (guint i = 0; i < cards->len; i++) {
		VCard *v = cards->pdata[i];
		g_autofree char *uid = vcard_text(v, "UID");
		if (!uid) {
			g_autofree char *u = g_uuid_string_random();
			uid = g_ascii_strup(u, -1);
			vcard_add(v, vprop_new("UID", uid));
		}
		/* The same card again replaces the one there. */
		Contact *old = NULL;
		for (guint k = 0; k < into->cards->len && !old; k++)
			if (!g_strcmp0(((Contact *)into->cards->pdata[k])->uid, uid))
				old = into->cards->pdata[k];
		g_autofree char *file = old ? g_strdup(old->file) : vdir_item_name(uid, ".vcf");
		g_autofree char *out = g_build_filename(into->dir, file, NULL);
		g_autofree char *data = vcard_write(v);
		if (vdir_write(out, data, strlen(data), NULL))
			n++;
	}
	store_reload_book(into);
	return n;
}

gboolean export_vcf(GPtrArray *cards, const char *path, GError **err)
{
	GString *s = g_string_new("");
	for (guint i = 0; i < cards->len; i++) {
		g_autofree char *t = vcard_write(((Contact *)cards->pdata[i])->card);
		g_string_append(s, t);
	}
	gboolean ok = g_file_set_contents(path, s->str, (gssize)s->len, err);
	g_string_free(s, TRUE);
	return ok;
}

/* ---- Watching for changes from elsewhere (the sync, other programs) ---- */

static GHashTable *mons;
static guint watch_id;
static void (*watch_cb)(void);

static gboolean watch_fire(gpointer u)
{
	(void)u;
	watch_id = 0;
	store_rescan();
	store_watch(watch_cb);
	if (watch_cb)
		watch_cb();
	return G_SOURCE_REMOVE;
}

static void on_change(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, gpointer u)
{
	(void)m; (void)f; (void)o; (void)e; (void)u;
	if (watch_id)
		g_source_remove(watch_id);
	watch_id = g_timeout_add(800, watch_fire, NULL);
}

static void watch_dir(const char *dir)
{
	if (g_hash_table_contains(mons, dir))
		return;
	g_autoptr(GFile) f = g_file_new_for_path(dir);
	GFileMonitor *m = g_file_monitor_directory(f, G_FILE_MONITOR_NONE, NULL, NULL);
	if (!m)
		return;
	g_signal_connect(m, "changed", G_CALLBACK(on_change), NULL);
	g_hash_table_replace(mons, g_strdup(dir), m);
}

void store_watch(void (*changed)(void))
{
	watch_cb = changed;
	if (!mons)
		mons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
	watch_dir(root_dir);
	for (guint i = 0; i < books->len; i++)
		watch_dir(((Book *)books->pdata[i])->dir);
}
