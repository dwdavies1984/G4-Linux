/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Birthdays calendar: read-only, made from the birthdays on Contacts' cards
 * (~/.local/share/g4linux/contacts, a folder of .vcf files per address book). Only the
 * name and BDAY lines are read here; Contacts owns the cards. */
#include "cal.h"

#include <stdlib.h>
#include <string.h>

char *contacts_root(void)
{
	return vdir_root(DAV_CARDDAV);
}

Calendar *birthdays_calendar(void)
{
	Calendar *c = g_new0(Calendar, 1);
	c->id = g_strdup("birthdays");
	c->name = g_strdup("Birthdays");
	c->color = 0x30b0c7;
	c->birthdays = TRUE;
	c->readonly = TRUE;
	c->visible = TRUE;
	c->events = g_ptr_array_new_with_free_func((GDestroyNotify)NULL);
	c->by_file = g_hash_table_new(g_str_hash, g_str_equal);
	return c;
}

/* vCard values escape , ; \ and newlines. */
static char *unescape(const char *v)
{
	GString *s = g_string_new("");
	for (const char *p = v; *p; p++) {
		if (*p == '\\' && p[1]) {
			p++;
			g_string_append_c(s, *p == 'n' || *p == 'N' ? ' ' : *p);
		} else {
			g_string_append_c(s, *p);
		}
	}
	return g_string_free(s, FALSE);
}

/* "1990-05-17", "19900517", "--0517", "--05-17", "1990-05-17T00:00:00Z". Apple writes
 * a birthday without a year as 1604 (with X-APPLE-OMIT-YEAR). */
static gboolean parse_bday(const char *v, int *y, int *m, int *d)
{
	char digits[16];
	int n = 0;
	gboolean no_year = g_str_has_prefix(v, "--");
	for (const char *p = v; *p && *p != 'T' && n < 15; p++)
		if (g_ascii_isdigit(*p))
			digits[n++] = *p;
	digits[n] = 0;
	if (no_year && n == 4) {
		*y = 0;
		*m = (digits[0] - '0') * 10 + digits[1] - '0';
		*d = (digits[2] - '0') * 10 + digits[3] - '0';
	} else if (n == 8) {
		long val = atol(digits);
		*y = (int)(val / 10000);
		*m = (int)(val / 100 % 100);
		*d = (int)(val % 100);
	} else {
		return FALSE;
	}
	if (*y == 1604 || *y < 1800)
		*y = 0;
	return *m >= 1 && *m <= 12 && *d >= 1 && *d <= 31;
}

typedef struct {
	char *name, *uid;
	int y, m, d;
} Card;

static void read_card(const char *text, GPtrArray *out, const char *path)
{
	/* Unfold: a line starting with a space or tab continues the one before. */
	GString *u = g_string_new("");
	for (const char *p = text; *p; p++) {
		if ((*p == '\r' || *p == '\n')) {
			const char *q = p;
			if (*q == '\r' && q[1] == '\n')
				q++;
			if (q[1] == ' ' || q[1] == '\t') {
				p = q + 1;
				continue;
			}
			g_string_append_c(u, '\n');
			p = q;
			continue;
		}
		g_string_append_c(u, *p);
	}
	Card c = {0};
	char *fn = NULL, *nname = NULL;
	gboolean group = FALSE, in = FALSE;
	char **lines = g_strsplit(u->str, "\n", -1);
	for (int i = 0; lines[i]; i++) {
		char *l = lines[i];
		if (!g_ascii_strncasecmp(l, "BEGIN:VCARD", 11)) {
			in = TRUE;
			continue;
		}
		if (!g_ascii_strncasecmp(l, "END:VCARD", 9)) {
			if (in && !group && c.m && (fn || nname)) {
				Card *k = g_new0(Card, 1);
				*k = c;
				k->name = g_strdup(fn && *fn ? fn : nname);
				k->uid = c.uid ? c.uid : g_strdup(path);
				g_ptr_array_add(out, k);
				c.uid = NULL;
			}
			g_free(c.uid);
			g_free(fn);
			g_free(nname);
			memset(&c, 0, sizeof c);
			fn = nname = NULL;
			group = in = FALSE;
			continue;
		}
		char *colon = strchr(l, ':');
		if (!colon)
			continue;
		*colon = 0;
		char *name = l, *value = colon + 1;
		char *dot = strchr(name, '.');      /* item1.BDAY */
		if (dot && dot < name + strcspn(name, ";"))
			name = dot + 1;
		g_autofree char *key = g_ascii_strup(name, strcspn(name, ";"));
		if (!strcmp(key, "FN")) {
			g_free(fn);
			fn = unescape(value);
		} else if (!strcmp(key, "N")) {
			char **parts = g_strsplit(value, ";", 5);
			int np = g_strv_length(parts);
			g_autofree char *fam = np > 0 ? unescape(parts[0]) : g_strdup("");
			g_autofree char *giv = np > 1 ? unescape(parts[1]) : g_strdup("");
			g_free(nname);
			nname = g_strstrip(g_strdup_printf("%s %s", giv, fam));
			g_strfreev(parts);
		} else if (!strcmp(key, "BDAY")) {
			parse_bday(value, &c.y, &c.m, &c.d);
		} else if (!strcmp(key, "UID")) {
			g_free(c.uid);
			c.uid = g_strstrip(g_strdup(value));
		} else if ((!strcmp(key, "KIND") || !strcmp(key, "X-ADDRESSBOOKSERVER-KIND")) && !g_ascii_strcasecmp(value, "group")) {
			group = TRUE;
		}
	}
	g_strfreev(lines);
	g_free(c.uid);
	g_free(fn);
	g_free(nname);
	g_string_free(u, TRUE);
}

static void event_clear(Event *e)
{
	g_free(e->file);
	g_free(e->uid);
	g_free(e->summary);
	g_free(e);
}

void birthdays_load(Calendar *c)
{
	for (guint i = 0; i < c->events->len; i++) {
		Event *e = c->events->pdata[i];
		editor_event_gone(e);
		if (selected.ev == e)
			memset(&selected, 0, sizeof selected);
		event_clear(e);
	}
	g_ptr_array_set_size(c->events, 0);
	g_hash_table_remove_all(c->by_file);
	g_autofree char *root = contacts_root();
	g_autoptr(GPtrArray) books = vdir_list(root);
	g_autoptr(GPtrArray) cards = g_ptr_array_new();
	for (guint b = 0; b < books->len; b++) {
		VdirInfo *info = books->pdata[b];
		GDir *d = g_dir_open(info->dir, 0, NULL);
		const char *name;
		while (d && (name = g_dir_read_name(d))) {
			if (name[0] == '.' || !g_str_has_suffix(name, ".vcf"))
				continue;
			g_autofree char *path = g_build_filename(info->dir, name, NULL);
			g_autofree char *text = NULL;
			gsize len;
			if (!g_file_get_contents(path, &text, &len, NULL) || len > 4 * 1024 * 1024 ||
			    !g_utf8_validate(text, (gssize)len, NULL))
				continue;
			/* Most cards have no birthday: skip them without unfolding. */
			if (!strstr(text, "BDAY") && !strstr(text, "bday"))
				continue;
			read_card(text, cards, path);
		}
		if (d)
			g_dir_close(d);
	}
	for (guint i = 0; i < cards->len; i++) {
		Card *k = cards->pdata[i];
		Event *e = g_new0(Event, 1);
		e->cal = c;
		e->file = g_strdup_printf("birthday-%u", i);
		e->uid = k->uid;
		e->summary = g_strdup_printf("%s’s Birthday", k->name);
		e->allday = TRUE;
		e->bday_y = k->y;
		e->bday_m = k->m;
		e->bday_d = k->d;
		e->start = day_start(k->y ? k->y : 1900, k->m, MIN(k->d, days_in_month(k->y ? k->y : 1900, k->m)));
		e->end = add_days(e->start, 1);
		e->last = G_MAXINT64;
		e->recurs = TRUE;
		g_ptr_array_add(c->events, e);
		g_hash_table_replace(c->by_file, e->file, e);
		g_free(k->name);
		g_free(k);
	}
}
