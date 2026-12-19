/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Loader: a folder's contents read with GIO into a GtkTreeStore, and kept in step.
 *
 * Reading is g_file_enumerate_children_async in batches of 256, so a folder of
 * thousands never stops the window. When the folder's monitor reports a change the
 * folder is read again a moment later and only the differences are applied: rows
 * that stay keep their selection, and a burst of changes costs one read.
 */
#include "files.h"
#include <string.h>
#include <time.h>

Entry dummy_entry = {.dummy = 1, .name = "Loading…", .base = "", .key = "", .fold = "", .kind = "", .type = ""};

/* For local folders the content type is guessed from the name only: reading every
 * file's first bytes to sniff it is too slow for a folder of thousands on a G4. The
 * tags are one getxattr each (GIO asks for just that attribute, not the whole list). */
#define ATTRS_BASE                                                                                          \
	"standard::name,standard::display-name,standard::type,standard::size,standard::is-hidden,"         \
	"standard::is-backup,standard::is-symlink,standard::symlink-target,standard::fast-content-type," \
	"time::modified,unix::mode,id::filesystem"
#define ATTRS_LOCAL ATTRS_BASE "," TAGS_ATTR
#define ATTRS_REMOTE ATTRS_BASE ",standard::icon,standard::content-type,standard::target-uri,trash::orig-path,trash::deletion-date"

static GHashTable *loaders;
static guint next_id = 1;
void thumbs_alive(guint id, gboolean alive);
void thumbs_forget(Entry *e);

Loader *loader_by_id(guint id)
{
	return loaders ? g_hash_table_lookup(loaders, GUINT_TO_POINTER(id)) : NULL;
}

const char *loader_attrs(gboolean remote)
{
	return remote ? ATTRS_REMOTE : ATTRS_LOCAL;
}

/* ---- Entries ---- */

static gboolean app_trusted(const char *path, guint32 mode)
{
	static const char *dirs[] = {"/Applications/", "/usr/share/applications/", "/usr/local/share/applications/", NULL};
	for (int i = 0; dirs[i]; i++)
		if (g_str_has_prefix(path, dirs[i]))
			return TRUE;
	g_autofree char *mine = g_build_filename(g_get_user_data_dir(), "applications", NULL);
	if (g_str_has_prefix(path, mine))
		return TRUE;
	return (mode & 0111) != 0;
}

static gboolean is_ascii(const char *s)
{
	for (; *s; s++)
		if ((guchar)*s >= 0x80)
			return FALSE;
	return TRUE;
}

/* A key that sorts names the way the Mac does, with plain strcmp: letters without
 * case or accents ("Ünïcödé" with the u's), and runs of digits by their value
 * ("file 2" before "file 10"; a run is written as its length, then its digits). It
 * is cheap to make for thousands of names, unlike g_utf8_collate_key_for_filename. */
static char *sort_key(const char *name)
{
	char *ascii = is_ascii(name) ? NULL : g_str_to_ascii(name, NULL);
	const char *s = ascii ? ascii : name;
	GString *k = g_string_sized_new(strlen(s) + 8);
	while (*s) {
		if (g_ascii_isdigit(*s)) {
			while (*s == '0' && g_ascii_isdigit(s[1]))
				s++;
			const char *e = s;
			while (g_ascii_isdigit(*e))
				e++;
			g_string_append_c(k, '\x01');
			g_string_append_c(k, (char)('0' + MIN(e - s, 70)));
			g_string_append_len(k, s, e - s);
			s = e;
		} else
			g_string_append_c(k, g_ascii_tolower(*s++));
	}
	g_free(ascii);
	/* Then the name itself, so different names never sort as equal. */
	g_string_append_c(k, '\x02');
	g_string_append(k, name);
	return g_string_free(k, FALSE);
}

/* One GIcon per content type, shared. */
static GIcon *type_icon(const char *type)
{
	static GHashTable *icons;
	if (!icons)
		icons = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, g_object_unref);
	GIcon *i = g_hash_table_lookup(icons, type);
	if (!i) {
		i = g_content_type_get_icon(type);
		g_hash_table_insert(icons, (char *)type, i);
	}
	return g_object_ref(i);
}

Entry *entry_new(GFile *dir, GFileInfo *info)
{
	Entry *e = g_new0(Entry, 1);
	const char *base = g_file_info_get_name(info);
	e->base = g_strdup(base);
	e->file = g_file_get_child(dir, base);
	e->info = g_object_ref(info);
	GFileType ft = g_file_info_get_file_type(info);
	e->is_dir = ft == G_FILE_TYPE_DIRECTORY;
	e->is_link = g_file_info_get_is_symlink(info);
	e->hidden = g_file_info_get_is_hidden(info) || g_file_info_get_is_backup(info);
	const char *dn = g_file_info_get_display_name(info);
	e->name = g_strdup(dn && *dn ? dn : base);
	const char *type = NULL;
	if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE))
		type = g_file_info_get_content_type(info);
	if (!type)
		type = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE);
	if (e->is_dir)
		type = "inode/directory";
	if (!type)
		type = "application/octet-stream";
	e->type = g_intern_string(type);
	e->size = e->is_dir ? -1 : (gint64)g_file_info_get_size(info);
	e->mtime = (gint64)g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED);
	guint32 mode = g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_MODE);
	const char *path = g_file_peek_path(e->file);

	if (!e->is_dir && (mode & 0111) &&
	    (!strcmp(type, "application/octet-stream") || g_content_type_is_a(type, "application/x-executable") ||
	     g_content_type_is_a(type, "application/x-sharedlib")))
		e->exec = 1;

	if (!e->is_dir && path && g_str_has_suffix(base, ".desktop") && app_trusted(path, mode)) {
		GDesktopAppInfo *a = g_desktop_app_info_new_from_filename(path);
		if (a) {
			e->app = G_APP_INFO(a);
			e->is_app = 1;
			const char *n = g_app_info_get_name(e->app);
			if (n && *n) {
				g_free(e->name);
				e->name = g_strdup(n);
			}
			GIcon *i = g_app_info_get_icon(e->app);
			if (i)
				e->icon = g_object_ref(i);
		}
	}
	if (!e->icon && !path && g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_ICON)) {
		GIcon *i = g_file_info_get_icon(info);
		if (i)
			e->icon = g_object_ref(i);
	}
	if (!e->icon)
		e->icon = e->is_dir ? file_place_icon(e->file, TRUE) : NULL;
	if (!e->icon && e->exec)
		e->icon = icon_for_names("application-x-executable", "text-x-script", NULL);
	if (!e->icon)
		e->icon = type_icon(e->type);

	if (e->is_app)
		e->kind = "Application";
	else if (e->is_link)
		e->kind = e->is_dir ? "Alias (folder)" : "Alias";
	else if (e->is_dir)
		e->kind = "Folder";
	else if (e->exec)
		e->kind = "Unix executable";
	else
		e->kind = kind_for_type(type);
	e->kind = g_intern_string(e->kind);
	e->cat = (guint8)kind_category(type, e->is_dir, e->is_app);
	e->tags = tags_of_info(info);

	e->key = sort_key(e->name);
	if (is_ascii(e->name))
		e->fold = g_ascii_strdown(e->name, -1);
	else {
		char *norm = g_utf8_normalize(e->name, -1, G_NORMALIZE_ALL);
		e->fold = g_utf8_casefold(norm ? norm : e->name, -1);
		g_free(norm);
	}
	e->can_thumb = !e->is_dir && thumbs_can(e->type, e->file);
	return e;
}

static void entry_clear(Entry *e)
{
	covers_entry_freed(e);
	thumbs_forget(e);
	g_clear_object(&e->file);
	g_clear_object(&e->info);
	g_clear_object(&e->icon);
	g_clear_object(&e->app);
	g_clear_pointer(&e->thumb, cairo_surface_destroy);
	g_clear_pointer(&e->base, g_free);
	g_clear_pointer(&e->name, g_free);
	g_clear_pointer(&e->key, g_free);
	g_clear_pointer(&e->fold, g_free);
	g_clear_pointer(&e->date_text, g_free);
	g_clear_pointer(&e->size_text, g_free);
}

void entry_free(Entry *e)
{
	if (!e || e->dummy)
		return;
	entry_clear(e);
	g_free(e);
}

/* The new reading of a file that changed, put in place of the old one: its row stays. */
static void entry_take(Entry *e, Entry *n)
{
	GtkTreeIter it = e->iter;
	Loader *owner = e->owner;
	gboolean sel = e->sel;
	entry_clear(e);
	*e = *n;
	e->iter = it;
	e->owner = owner;
	e->sel = sel;
	e->lru = NULL;
	g_free(n);
}

static gboolean entry_differs(Entry *e, GFileInfo *info)
{
	if ((g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) != e->is_dir)
		return TRUE;
	if ((gint64)g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED) != e->mtime)
		return TRUE;
	if (!e->is_dir && (gint64)g_file_info_get_size(info) != e->size)
		return TRUE;
	if (g_file_info_get_is_symlink(info) != (gboolean)e->is_link)
		return TRUE;
	const char *dn = g_file_info_get_display_name(info);
	if (!e->is_app && dn && strcmp(dn, e->name))
		return TRUE;
	guint32 m = g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_MODE);
	guint32 om = g_file_info_get_attribute_uint32(e->info, G_FILE_ATTRIBUTE_UNIX_MODE);
	return m != om || tags_of_info(info) != e->tags;
}

/* ---- Sorting ----
 * The rows are kept in order here rather than by GtkTreeSortable, whose sorting reads
 * every compared row through gtk_tree_model_get: entries are sorted in C and put in
 * their places directly. */

/* ---- Group By ----
 * A section is a rank, worked out from the entry each time it is compared: cheap
 * sums, except a date older than this year, which needs its year. */

static gint64 day0, year0, month0[13];   /* local midnight today; the year's and its months' starts */
static int this_year;

static void group_clock(void)
{
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
	tm.tm_isdst = -1;
	day0 = (gint64)mktime(&tm);
	this_year = tm.tm_year + 1900;
	for (int m = 0; m <= 12; m++) {
		struct tm t = {0};
		t.tm_year = m < 12 ? tm.tm_year : tm.tm_year + 1;
		t.tm_mon = m % 12;
		t.tm_mday = 1;
		t.tm_isdst = -1;
		month0[m] = (gint64)mktime(&t);
	}
	year0 = month0[0];
}

int group_rank(const Entry *e, int group)
{
	switch (group) {
	case GROUP_NAME: {
		char c = e->key ? e->key[0] : 0;
		return c >= 'a' && c <= 'z' ? 1 + (c - 'a') : 0;
	}
	case GROUP_KIND:
		return e->cat;
	case GROUP_DATE: {
		if (!day0)
			group_clock();
		gint64 t = e->mtime;
		if (t >= day0)
			return 0;
		if (t >= day0 - 86400)
			return 1;
		if (t >= day0 - 7 * 86400)
			return 2;
		if (t >= day0 - 30 * 86400)
			return 3;
		if (t >= year0) {
			int m = 11;
			while (m > 0 && t < month0[m])
				m--;
			return 100 + (11 - m);   /* this year's later months first */
		}
		time_t tt = (time_t)t;
		struct tm tm;
		if (t <= 0 || !localtime_r(&tt, &tm))
			return 9999;
		return 1000 + MAX(0, this_year - (tm.tm_year + 1900));
	}
	case GROUP_SIZE:
		if (e->is_dir)
			return 7;
		if (e->size <= 0)
			return 5;
		if (e->size < 100 * 1000)
			return 4;
		if (e->size < 1000 * 1000)
			return 3;
		if (e->size < 100 * 1000 * 1000)
			return 2;
		if (e->size < 1000 * 1000 * 1000)
			return 1;
		return 0;
	case GROUP_TAGS:
		for (int i = 0; i < N_TAGS; i++)
			if (e->tags & (1 << i))
				return i;
		return e->tags & TAG_OTHER ? N_TAGS : N_TAGS + 1;
	}
	return 0;
}

const char *group_title(const Entry *e, int group)
{
	static const char *kinds[N_CATS] = {"Folders", "Applications", "Documents", "PDF Documents", "Text", "Pictures", "Music",
					    "Videos", "Spreadsheets", "Presentations", "Archives", "Other"};
	static const char *sizes[8] = {"More than 1 GB", "100 MB to 1 GB", "1 MB to 100 MB", "100 KB to 1 MB",
				       "Less than 100 KB", "Zero bytes", "", "Folders"};
	static const char *days[4] = {"Today", "Yesterday", "Previous 7 Days", "Previous 30 Days"};
	int r = group_rank(e, group);
	switch (group) {
	case GROUP_NAME: {
		static char letters[27][2];
		if (r == 0)
			return "#";
		letters[r][0] = (char)('A' + r - 1);
		return letters[r];
	}
	case GROUP_KIND:
		return kinds[MIN(r, N_CATS - 1)];
	case GROUP_SIZE:
		return sizes[CLAMP(r, 0, 7)];
	case GROUP_TAGS:
		return r < N_TAGS ? tag_names[r] : r == N_TAGS ? "Other Tags" : "No Tags";
	case GROUP_DATE:
		if (r < 4)
			return days[r];
		if (r == 9999)
			return "Long Ago";
		if (r < 1000) {
			/* The month's name, as the system's language has it. */
			int m = 11 - (r - 100);
			GDateTime *d = g_date_time_new_local(this_year, m + 1, 1, 0, 0, 0);
			char *n = d ? g_date_time_format(d, "%B") : g_strdup("Earlier");
			const char *t = g_intern_string(n);
			g_free(n);
			if (d)
				g_date_time_unref(d);
			return t;
		}
		char y[16];
		snprintf(y, sizeof y, "%d", this_year - (r - 1000));
		return g_intern_string(y);
	}
	return "";
}

/* ---- Sorting ----
 * The rows are kept in order here rather than by GtkTreeSortable, whose sorting reads
 * every compared row through gtk_tree_model_get: entries are sorted in C and put in
 * their places directly. With Group By, the sections come first, each in its order. */

static int entry_cmp(const Entry *a, const Entry *b, int sort, GtkSortType order, int group)
{
	if (a->dummy || b->dummy)
		return (int)b->dummy - (int)a->dummy;
	if (sort == SORT_NAME && !group && prefs.folders_top && a->is_dir != b->is_dir)
		return a->is_dir ? -1 : 1;     /* Keep folders on top (Preferences), whichever way it runs */
	if (group) {
		int ga = group_rank(a, group), gb = group_rank(b, group);
		if (ga != gb)
			return ga < gb ? -1 : 1;
	}
	int r = 0;
	switch (sort) {
	case SORT_DATE:
		r = (a->mtime > b->mtime) - (a->mtime < b->mtime);
		break;
	case SORT_SIZE:
		r = (a->size > b->size) - (a->size < b->size);
		break;
	case SORT_KIND:
		r = strcmp(a->kind, b->kind);
		break;
	}
	if (sort == SORT_NAME || !r) {
		/* Ties go by name, A to Z, whichever way the column runs. */
		int n = strcmp(a->key, b->key);
		if (sort == SORT_NAME)
			r = n;
		else
			return n;
	}
	return order == GTK_SORT_DESCENDING ? -r : r;
}

static void store_order(GtkTreeStore *s, int *sort, GtkSortType *order, int *group)
{
	*sort = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(s), "g4-sort"));
	*order = (GtkSortType)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(s), "g4-order"));
	*group = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(s), "g4-group"));
	if (*group == GROUP_DATE)
		group_clock();
}

static int sort_sort, sort_group;
static GtkSortType sort_order;

static int qcmp(const void *x, const void *y)
{
	return entry_cmp(*(Entry *const *)x, *(Entry *const *)y, sort_sort, sort_order, sort_group);
}

static void sort_entries(GPtrArray *a, int sort, GtkSortType order, int group)
{
	sort_sort = sort;
	sort_order = order;
	sort_group = group;
	qsort(a->pdata, a->len, sizeof(gpointer), qcmp);
}

GtkTreeStore *store_new(int sort, GtkSortType order, int group)
{
	GtkTreeStore *s = gtk_tree_store_new(N_COLS, G_TYPE_POINTER);
	g_object_set_data(G_OBJECT(s), "g4-sort", GINT_TO_POINTER(sort));
	g_object_set_data(G_OBJECT(s), "g4-order", GINT_TO_POINTER(order));
	g_object_set_data(G_OBJECT(s), "g4-group", GINT_TO_POINTER(group));
	return s;
}

static void reorder_level(GtkTreeStore *s, GtkTreeIter *parent, int sort, GtkSortType order, int group)
{
	GtkTreeModel *m = GTK_TREE_MODEL(s);
	GtkTreeIter it;
	int n = gtk_tree_model_iter_n_children(m, parent);
	if (n < 1 || !gtk_tree_model_iter_children(m, &it, parent))
		return;
	GPtrArray *a = g_ptr_array_sized_new(n);
	GHashTable *pos = g_hash_table_new(NULL, NULL);
	int i = 0;
	do {
		Entry *e = row_entry(m, &it);
		g_ptr_array_add(a, e);
		g_hash_table_insert(pos, e, GINT_TO_POINTER(i++));
		if (e && e->is_dir && gtk_tree_model_iter_has_child(m, &it))
			reorder_level(s, &it, sort, order, group);
	} while (gtk_tree_model_iter_next(m, &it));
	sort_entries(a, sort, order, group);
	int *new_order = g_new(int, n);
	for (int k = 0; k < n; k++)
		new_order[k] = GPOINTER_TO_INT(g_hash_table_lookup(pos, a->pdata[k]));
	gtk_tree_store_reorder(s, parent, new_order);
	g_free(new_order);
	g_hash_table_destroy(pos);
	g_ptr_array_free(a, TRUE);
}

void store_set_sort(GtkTreeStore *s, int sort, GtkSortType order)
{
	g_object_set_data(G_OBJECT(s), "g4-sort", GINT_TO_POINTER(sort));
	g_object_set_data(G_OBJECT(s), "g4-order", GINT_TO_POINTER(order));
	int so, gr;
	GtkSortType o;
	store_order(s, &so, &o, &gr);
	reorder_level(s, NULL, sort, order, gr);
}

void store_set_group(GtkTreeStore *s, int group)
{
	g_object_set_data(G_OBJECT(s), "g4-group", GINT_TO_POINTER(group));
	int so, gr;
	GtkSortType o;
	store_order(s, &so, &o, &gr);
	reorder_level(s, NULL, so, o, gr);
}

/* A row whose entry changed (a new date, say) moves to its new place. */
static void reposition(Loader *l, Entry *e, GtkTreeIter *parent)
{
	int sort, group;
	GtkSortType order;
	store_order(l->store, &sort, &order, &group);
	GtkTreeModel *m = GTK_TREE_MODEL(l->store);
	GtkTreeIter it = e->iter, prev = e->iter;
	gboolean bad = FALSE;
	if (gtk_tree_model_iter_previous(m, &prev) && entry_cmp(row_entry(m, &prev), e, sort, order, group) > 0)
		bad = TRUE;
	if (gtk_tree_model_iter_next(m, &it) && entry_cmp(e, row_entry(m, &it), sort, order, group) > 0)
		bad = TRUE;
	if (!bad)
		return;
	GtkTreeIter k;
	if (!gtk_tree_model_iter_children(m, &k, parent))
		return;
	do {
		Entry *o = row_entry(m, &k);
		if (o != e && entry_cmp(e, o, sort, order, group) < 0) {
			gtk_tree_store_move_before(l->store, &e->iter, &k);
			return;
		}
	} while (gtk_tree_model_iter_next(m, &k));
	gtk_tree_store_move_before(l->store, &e->iter, NULL);
}

/* ---- Reading ---- */

static void start_read(Loader *l);

static gboolean parent_iter(Loader *l, GtkTreeIter *it)
{
	if (!l->parent)
		return FALSE;
	GtkTreePath *p = gtk_tree_row_reference_get_path(l->parent);
	if (!p)
		return FALSE;
	gboolean ok = gtk_tree_model_get_iter(GTK_TREE_MODEL(l->store), it, p);
	gtk_tree_path_free(p);
	return ok;
}

static void kid_free(gpointer p)
{
	loader_free(p);
}

static void remove_entry(Loader *l, Entry *e)
{
	/* The row goes first (with any rows of a folder opened under it), then what
	 * described them. */
	gtk_tree_store_remove(l->store, &e->iter);
	gpointer kk, kid;
	if (g_hash_table_steal_extended(l->kids, e->base, &kk, &kid)) {
		/* Its rows went with this one; loader_free only frees what described them. */
		g_free(kk);
		loader_free(kid);
	}
	g_hash_table_remove(l->entries, e->base);
	entry_free(e);
}

static void remove_dummies(Loader *l, GtkTreeIter *parent)
{
	GtkTreeIter k;
	GtkTreeModel *m = GTK_TREE_MODEL(l->store);
	if (!gtk_tree_model_iter_children(m, &k, parent))
		return;
	gboolean more = TRUE;
	while (more) {
		Entry *e = row_entry(m, &k);
		if (e && e->dummy)
			more = gtk_tree_store_remove(l->store, &k);
		else
			more = gtk_tree_model_iter_next(m, &k);
	}
}

/* A search's items come from many folders: each is known by its path, which the
 * search puts in its GFileInfo as "g4::path". */
static const char *info_key(Loader *l, GFileInfo *info)
{
	return l->virt ? g_file_info_get_attribute_byte_string(info, "g4::path") : g_file_info_get_name(info);
}

static Entry *loader_entry(Loader *l, GFileInfo *info)
{
	if (!l->virt)
		return entry_new(l->dir, info);
	const char *path = info_key(l, info);
	char *dir = g_path_get_dirname(path);
	GFile *d = g_file_new_for_path(dir);
	Entry *e = entry_new(d, info);
	g_free(e->base);
	e->base = g_strdup(path);
	g_object_unref(d);
	g_free(dir);
	return e;
}

static void apply(Loader *l)
{
	GtkTreeIter pit, *parent = NULL;
	if (l->parent) {
		if (!parent_iter(l, &pit))
			return;
		parent = &pit;
	}
	GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
	GPtrArray *add = g_ptr_array_new();
	for (guint i = 0; i < l->batch->len; i++) {
		GFileInfo *info = l->batch->pdata[i];
		const char *base = info_key(l, info);
		if (!base || g_hash_table_contains(seen, base))
			continue;
		if (!l->virt && !l->hidden && (g_file_info_get_is_hidden(info) || g_file_info_get_is_backup(info)))
			continue;
		/* A "._" companion is part of its file (files.h): never shown, even with
		 * hidden files showing, and not in the Trash either. */
		const char *slash = strrchr(base, '/');
		if (name_is_appledouble(slash ? slash + 1 : base) ||
		    name_is_appledouble(g_file_info_get_display_name(info)))
			continue;
		g_hash_table_add(seen, (char *)base);
		Entry *e = g_hash_table_lookup(l->entries, base);
		if (!e) {
			g_ptr_array_add(add, info);
		} else if (entry_differs(e, info)) {
			gboolean was_dir = e->is_dir;
			Entry *n = loader_entry(l, info);
			if ((gboolean)n->is_dir != was_dir) {
				entry_free(n);
				remove_entry(l, e);
				g_ptr_array_add(add, info);
				continue;
			}
			g_hash_table_steal(l->entries, base);
			entry_take(e, n);
			g_hash_table_replace(l->entries, e->base, e);
			gtk_tree_store_set(l->store, &e->iter, COL_ENTRY, e, -1);
			reposition(l, e, parent);
		}
	}
	GPtrArray *gone = g_ptr_array_new();
	GHashTableIter hi;
	gpointer k, v;
	g_hash_table_iter_init(&hi, l->entries);
	while (g_hash_table_iter_next(&hi, &k, &v))
		if (!g_hash_table_contains(seen, k))
			g_ptr_array_add(gone, v);
	for (guint i = 0; i < gone->len; i++)
		remove_entry(l, gone->pdata[i]);
	g_ptr_array_free(gone, TRUE);

	if (add->len) {
		/* The new ones sorted, then merged into the rows in one pass. */
		int sort, group;
		GtkSortType order;
		store_order(l->store, &sort, &order, &group);
		GPtrArray *ne = g_ptr_array_sized_new(add->len);
		for (guint i = 0; i < add->len; i++) {
			Entry *e = loader_entry(l, add->pdata[i]);
			e->owner = l;
			g_ptr_array_add(ne, e);
		}
		sort_entries(ne, sort, order, group);
		GtkTreeModel *m = GTK_TREE_MODEL(l->store);
		GtkTreeIter cur;
		gboolean more = gtk_tree_model_iter_children(m, &cur, parent);
		for (guint i = 0; i < ne->len; i++) {
			Entry *e = ne->pdata[i];
			while (more) {
				Entry *o = row_entry(m, &cur);
				if (o && !o->dummy && entry_cmp(o, e, sort, order, group) > 0)
					break;
				more = gtk_tree_model_iter_next(m, &cur);
			}
			if (more) {
				gtk_tree_store_insert_before(l->store, &e->iter, parent, &cur);
				gtk_tree_store_set(l->store, &e->iter, COL_ENTRY, e, -1);
			} else
				gtk_tree_store_insert_with_values(l->store, &e->iter, parent, -1, COL_ENTRY, e, -1);
			g_hash_table_insert(l->entries, e->base, e);
			if (e->is_dir) {
				GtkTreeIter d;
				gtk_tree_store_insert_with_values(l->store, &d, &e->iter, -1, COL_ENTRY, &dummy_entry, -1);
			}
		}
		g_ptr_array_free(ne, TRUE);
	}
	/* A folder opened in List view: its "Loading…" row goes once the real ones are in. */
	if (parent && !l->loaded)
		remove_dummies(l, parent);
	g_ptr_array_free(add, TRUE);
	g_hash_table_destroy(seen);
}

static void read_done(Loader *l, GError *err)
{
	guint id = l->id;
	l->busy = FALSE;
	if (err && !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		if (!l->loaded) {
			g_clear_error(&l->error);
			l->error = err;
			err = NULL;
		}
	}
	g_clear_error(&err);
	gint64 ta = g_get_monotonic_time();
	if (!l->error || l->loaded)
		apply(l);
	if (debug_fps && l->batch && l->batch->len > 200)
		g_printerr("loader: %u items read in %.0f ms, rows made in %.0f ms\n", l->batch->len, (ta - l->started) / 1000.0,
			   (g_get_monotonic_time() - ta) / 1000.0);
	else if (l->parent) {
		GtkTreeIter pit;
		if (parent_iter(l, &pit))
			remove_dummies(l, &pit);
	}
	g_clear_pointer(&l->batch, g_ptr_array_unref);
	l->took = g_get_monotonic_time() - l->started;  /* reading and filling the rows */
	gboolean first = !l->loaded;
	l->loaded = TRUE;
	if (first && l->done)
		l->done(l, l->data);
	else if (!first && l->changed)
		l->changed(l, l->data);
	l = loader_by_id(id);
	if (l && l->again)
		loader_refresh_soon(l);
}

static void on_next(GObject *src, GAsyncResult *res, gpointer id)
{
	GFileEnumerator *en = G_FILE_ENUMERATOR(src);
	GError *err = NULL;
	GList *got = g_file_enumerator_next_files_finish(en, res, &err);
	Loader *l = loader_by_id(GPOINTER_TO_UINT(id));
	if (!l) {
		g_list_free_full(got, g_object_unref);
		g_clear_error(&err);
		g_object_unref(en);
		return;
	}
	for (GList *i = got; i; i = i->next)
		g_ptr_array_add(l->batch, i->data);
	if (err || !got) {
		g_list_free(got);
		g_object_unref(en);
		read_done(l, err);
		return;
	}
	g_list_free(got);
	g_file_enumerator_next_files_async(en, 256, G_PRIORITY_DEFAULT, l->cancel, on_next, id);
}

static void on_enum(GObject *src, GAsyncResult *res, gpointer id)
{
	GError *err = NULL;
	GFileEnumerator *en = g_file_enumerate_children_finish(G_FILE(src), res, &err);
	Loader *l = loader_by_id(GPOINTER_TO_UINT(id));
	if (!l) {
		g_clear_object(&en);
		g_clear_error(&err);
		return;
	}
	if (!en) {
		read_done(l, err);
		return;
	}
	g_file_enumerator_next_files_async(en, 256, G_PRIORITY_DEFAULT, l->cancel, on_next, id);
}

static void start_read(Loader *l)
{
	l->busy = TRUE;
	l->again = FALSE;
	l->batch = g_ptr_array_new_with_free_func(g_object_unref);
	l->started = g_get_monotonic_time();
	g_clear_object(&l->cancel);
	l->cancel = g_cancellable_new();
	if (l->virt) {
		g_clear_pointer(&l->batch, g_ptr_array_unref);
		search_start(l);   /* back through loader_search_done */
		return;
	}
	g_file_enumerate_children_async(l->dir, l->remote ? ATTRS_REMOTE : ATTRS_LOCAL, G_FILE_QUERY_INFO_NONE,
					G_PRIORITY_DEFAULT, l->cancel, on_enum, GUINT_TO_POINTER(l->id));
}

void loader_search_done(guint id, GPtrArray *infos, GError *err)
{
	Loader *l = loader_by_id(id);
	if (!l) {
		if (infos)
			g_ptr_array_unref(infos);
		g_clear_error(&err);
		return;
	}
	l->batch = infos ? infos : g_ptr_array_new_with_free_func(g_object_unref);
	read_done(l, err);
}

static gboolean refresh_now(gpointer p)
{
	Loader *l = p;
	l->refresh_id = 0;
	if (l->busy)
		l->again = TRUE;
	else
		start_read(l);
	return G_SOURCE_REMOVE;
}

void loader_refresh_soon(Loader *l)
{
	if (l->busy) {
		l->again = TRUE;
		return;
	}
	if (l->refresh_id)
		return;
	/* A big folder that took long to read isn't read again many times a second. */
	guint ms = CLAMP((guint)(l->took / 1000) * 3, 120, 2000);
	l->refresh_id = g_timeout_add(ms, refresh_now, l);
}

static void on_monitor(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent ev, gpointer p)
{
	(void)m;
	(void)f;
	(void)o;
	if (ev == G_FILE_MONITOR_EVENT_PRE_UNMOUNT || ev == G_FILE_MONITOR_EVENT_UNMOUNTED)
		return;
	loader_refresh_soon(p);
}

Loader *loader_new(GFile *dir, GtkTreeStore *store, GtkTreeIter *parent, gboolean hidden,
		   LoaderFn done, LoaderFn changed, gpointer data)
{
	Loader *l = g_new0(Loader, 1);
	l->id = next_id++;
	if (!loaders)
		loaders = g_hash_table_new(NULL, NULL);
	g_hash_table_insert(loaders, GUINT_TO_POINTER(l->id), l);
	thumbs_alive(l->id, TRUE);
	l->dir = g_object_ref(dir);
	l->store = g_object_ref(store);
	if (parent) {
		GtkTreePath *p = gtk_tree_model_get_path(GTK_TREE_MODEL(store), parent);
		l->parent = gtk_tree_row_reference_new(GTK_TREE_MODEL(store), p);
		gtk_tree_path_free(p);
	}
	l->entries = g_hash_table_new(g_str_hash, g_str_equal);
	l->kids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, kid_free);
	l->hidden = hidden;
	l->virt = file_is_virtual(dir);
	l->remote = !l->virt && !g_file_is_native(dir);
	l->done = done;
	l->changed = changed;
	l->data = data;
	if (!l->virt)
		l->monitor = g_file_monitor_directory(dir, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (l->monitor) {
		g_file_monitor_set_rate_limit(l->monitor, 400);
		g_signal_connect(l->monitor, "changed", G_CALLBACK(on_monitor), l);
	}
	start_read(l);
	return l;
}

void loader_free(Loader *l)
{
	if (!l)
		return;
	g_hash_table_remove(loaders, GUINT_TO_POINTER(l->id));
	thumbs_alive(l->id, FALSE);
	if (l->virt)
		search_forget(l);
	if (l->cancel) {
		g_cancellable_cancel(l->cancel);
		g_object_unref(l->cancel);
	}
	if (l->monitor) {
		g_signal_handlers_disconnect_by_data(l->monitor, l);
		g_file_monitor_cancel(l->monitor);
		g_object_unref(l->monitor);
	}
	if (l->refresh_id)
		g_source_remove(l->refresh_id);
	g_hash_table_destroy(l->kids);
	GHashTableIter hi;
	gpointer k, v;
	g_hash_table_iter_init(&hi, l->entries);
	while (g_hash_table_iter_next(&hi, &k, &v))
		entry_free(v);
	g_hash_table_destroy(l->entries);
	g_clear_pointer(&l->batch, g_ptr_array_unref);
	g_clear_pointer(&l->parent, gtk_tree_row_reference_free);
	g_clear_error(&l->error);
	g_object_unref(l->store);
	g_object_unref(l->dir);
	g_free(l);
}

Entry *loader_find(Loader *l, GFile *file)
{
	if (!l || !file)
		return NULL;
	if (l->virt) {
		const char *path = g_file_peek_path(file);
		return path ? g_hash_table_lookup(l->entries, path) : NULL;
	}
	GFile *p = g_file_get_parent(file);
	Entry *e = NULL;
	if (p && g_file_equal(p, l->dir)) {
		char *b = g_file_get_basename(file);
		e = b ? g_hash_table_lookup(l->entries, b) : NULL;
		g_free(b);
	}
	if (!e && l->remote) {
		/* Names in trash:/// and some other places differ from their basenames. */
		GHashTableIter hi;
		gpointer k, v;
		g_hash_table_iter_init(&hi, l->entries);
		while (!e && g_hash_table_iter_next(&hi, &k, &v))
			if (g_file_equal(((Entry *)v)->file, file))
				e = v;
	}
	g_clear_object(&p);
	return e;
}

/* Tags were changed (ops.c): every row showing the file shows them at once, before
 * the folder is read again. */
void entries_set_tags(GFile *file, guint8 tags)
{
	if (!loaders)
		return;
	GHashTableIter hi;
	gpointer k, v;
	g_hash_table_iter_init(&hi, loaders);
	while (g_hash_table_iter_next(&hi, &k, &v)) {
		Loader *l = v;
		Entry *e = loader_find(l, file);
		if (!e || e->tags == tags || !l->loaded)
			continue;
		e->tags = tags;
		GtkTreeModel *m = GTK_TREE_MODEL(l->store);
		GtkTreePath *p = gtk_tree_model_get_path(m, &e->iter);
		gtk_tree_model_row_changed(m, p, &e->iter);
		gtk_tree_path_free(p);
	}
}
