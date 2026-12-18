/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The fonts: fontconfig's list of them (outline fonts only: the X server's old bitmap
 * fonts aren't for documents), by family.
 *
 * Yours are in ~/.local/share/fonts: installing copies a font there (and fc-cache
 * catalogues it), removing puts it in the Trash. The computer's (in /usr/share/fonts)
 * are left alone, but any font may be turned off: fontconfig is told to pass it over,
 * in ~/.config/fontconfig/conf.d/80-g4-fontbook.conf (a <rejectfont> of its files), so
 * no program sees it. The fonts G4 Linux draws its menus and windows with can't be. */
#include "fontbook.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include <fontconfig/fcfreetype.h>
#include <glib/gstdio.h>
#include <pango/pangofc-fontmap.h>
#include <stdlib.h>
#include <string.h>

const char *const collection_names[COL_N] = {"All Fonts", "Computer", "User", "English", "Fixed Width"};

static GPtrArray *families;       /* Family* */
static GHashTable *by_name;       /* name -> Family* */
static GHashTable *off_files;     /* path -> path: the files turned off */
static GList *listeners;
static GHashTable *previewed;
static GPtrArray *sets;           /* FcFontSet*: the lists the faces' patterns are in */     /* files opened to look at: this program's alone, not listed */

static void face_free(Face *f)
{
	g_free(f->style);
	g_free(f->file);
	g_free(f->fullname);
	g_free(f->postscript);
	g_free(f->format);
	if (f->also)
		g_ptr_array_unref(f->also);
	if (f->desc)
		pango_font_description_free(f->desc);
	g_free(f);
}

static void family_free(Family *f)
{
	g_free(f->name);
	g_ptr_array_unref(f->faces);
	g_free(f);
}

static char *user_dir(void)
{
	return g_build_filename(g_get_user_data_dir(), "fonts", NULL);
}

static gboolean is_user(const char *file)
{
	char *d = user_dir(), *old = g_build_filename(g_get_home_dir(), ".fonts", NULL);
	gboolean r = g_str_has_prefix(file, d) || g_str_has_prefix(file, old);
	g_free(d);
	g_free(old);
	return r;
}

/* ---- Turned off: our part of fontconfig's settings ---- */

static char *off_conf(void)
{
	return g_build_filename(g_get_user_config_dir(), "fontconfig", "conf.d", "80-g4-fontbook.conf", NULL);
}

static char *unescape(const char *s)
{
	GString *o = g_string_new(NULL);
	static const struct { const char *e, *c; } ents[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}};
	while (*s) {
		gboolean done = FALSE;
		for (guint i = 0; i < G_N_ELEMENTS(ents) && !done; i++)
			if (g_str_has_prefix(s, ents[i].e)) {
				g_string_append(o, ents[i].c);
				s += strlen(ents[i].e);
				done = TRUE;
			}
		if (!done)
			g_string_append_c(o, *s++);
	}
	return g_string_free(o, FALSE);
}

static void off_load(void)
{
	if (off_files)
		g_hash_table_remove_all(off_files);
	else
		off_files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	char *p = off_conf(), *text = NULL;
	if (g_file_get_contents(p, &text, NULL, NULL))
		for (char *g = strstr(text, "<glob>"); g; g = strstr(g, "<glob>")) {
			g += 6;
			char *e = strstr(g, "</glob>");
			if (!e)
				break;
			char *raw = g_strndup(g, (gsize)(e - g)), *path = unescape(raw);
			g_hash_table_add(off_files, path);
			g_free(raw);
			g = e;
		}
	g_free(text);
	g_free(p);
}

static void off_save(void)
{
	char *p = off_conf(), *dir = g_path_get_dirname(p);
	if (!g_hash_table_size(off_files)) {
		g_unlink(p);
	} else {
		GString *x = g_string_new("<?xml version=\"1.0\"?>\n<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
					  "<!-- The fonts turned off in Font Book (g4-fontbook), which writes this. -->\n"
					  "<fontconfig>\n  <selectfont>\n    <rejectfont>\n");
		GList *keys = g_list_sort(g_hash_table_get_keys(off_files), (GCompareFunc)strcmp);
		for (GList *k = keys; k; k = k->next) {
			char *e = g_markup_escape_text(k->data, -1);
			g_string_append_printf(x, "      <glob>%s</glob>\n", e);
			g_free(e);
		}
		g_list_free(keys);
		g_string_append(x, "    </rejectfont>\n  </selectfont>\n</fontconfig>\n");
		g_mkdir_with_parents(dir, 0755);
		g_file_set_contents(p, x->str, -1, NULL);
		g_string_free(x, TRUE);
	}
	g_free(dir);
	g_free(p);
}

/* ---- The list ---- */

static char *pat_string(FcPattern *p, const char *obj)
{
	FcChar8 *s = NULL;
	return FcPatternGetString(p, obj, 0, &s) == FcResultMatch && s ? g_strdup((char *)s) : NULL;
}

static int pat_int(FcPattern *p, const char *obj, int def)
{
	int v;
	return FcPatternGetInteger(p, obj, 0, &v) == FcResultMatch ? v : def;
}

static gboolean looking;          /* (reading a file opened to look at) */

static int rank(Face *f)
{
	if (!f->format)
		return 0;
	return !strcmp(f->format, "CFF") || !strcmp(f->format, "TrueType") ? 3 : !strcmp(f->format, "Type 1") ? 1 : 2;
}

static void add_face(FcPattern *p, gboolean off)
{
	FcBool variable = FcFalse;
	if (FcPatternGetBool(p, FC_VARIABLE, 0, &variable) == FcResultMatch && variable)
		return;      /* (a variable font's own entry: its named styles come as faces) */
	char *family = pat_string(p, FC_FAMILY), *file = pat_string(p, FC_FILE);
	if (!family || !file || (previewed && !off && families && g_hash_table_contains(previewed, file) && !looking)) {
		g_free(family);
		g_free(file);
		return;
	}
	Family *fam = g_hash_table_lookup(by_name, family);
	if (!fam) {
		fam = g_new0(Family, 1);
		fam->name = family;
		fam->faces = g_ptr_array_new_with_free_func((GDestroyNotify)face_free);
		g_hash_table_insert(by_name, fam->name, fam);
		g_ptr_array_add(families, fam);
	} else
		g_free(family);
	Face *f = g_new0(Face, 1);
	f->family = fam;
	f->file = file;
	f->style = pat_string(p, FC_STYLE);
	if (!f->style)
		f->style = g_strdup("Regular");
	f->fullname = pat_string(p, FC_FULLNAME);
	if (!f->fullname)
		f->fullname = g_strdup_printf("%s %s", fam->name, f->style);
	f->postscript = pat_string(p, FC_POSTSCRIPT_NAME);
	f->format = pat_string(p, FC_FONTFORMAT);
	f->index = pat_int(p, FC_INDEX, 0);
	f->weight = pat_int(p, FC_WEIGHT, FC_WEIGHT_REGULAR);
	f->slant = pat_int(p, FC_SLANT, FC_SLANT_ROMAN);
	f->width = pat_int(p, FC_WIDTH, FC_WIDTH_NORMAL);
	f->mono = pat_int(p, FC_SPACING, FC_PROPORTIONAL) >= FC_MONO;
	FcLangSet *ls = NULL;
	f->english = FcPatternGetLangSet(p, FC_LANG, 0, &ls) == FcResultMatch && FcLangSetHasLang(ls, (const FcChar8 *)"en") == FcLangEqual;
	f->user = is_user(file);
	f->disabled = off;
	f->pat = p;            /* (its font set is kept while the list is: see sets) */
	f->desc = pango_fc_font_description_from_pattern(p, FALSE);
	fam->user |= f->user;
	fam->mono |= f->mono;
	fam->english |= f->english;
	/* The same face twice (OpenType and Type 1 copies, as URW's fonts come): one shown,
	 * the better kind; the other's file kept with it, for turning off and removing. */
	for (guint i = 0; i < fam->faces->len; i++) {
		Face *o = fam->faces->pdata[i];
		if (g_ascii_strcasecmp(o->style, f->style))     /* (a Type 1 copy may give another weight) */
			continue;
		Face *keep = rank(f) > rank(o) ? f : o, *drop = keep == f ? o : f;
		if (!keep->also)
			keep->also = g_ptr_array_new_with_free_func(g_free);
		g_ptr_array_add(keep->also, g_strdup(drop->file));
		for (guint j = 0; drop->also && j < drop->also->len; j++)
			g_ptr_array_add(keep->also, g_strdup(drop->also->pdata[j]));
		if (keep == f) {
			fam->off += f->disabled - o->disabled;
			fam->faces->pdata[i] = f;
			face_free(o);
		} else
			face_free(f);
		return;
	}
	fam->off += off;
	g_ptr_array_add(fam->faces, f);
}

/* Upright before slanted, lightest first, the normal width before the narrow and wide. */
static gint by_face(gconstpointer a, gconstpointer b)
{
	const Face *x = *(Face *const *)a, *y = *(Face *const *)b;
	int wx = abs(x->width - FC_WIDTH_NORMAL), wy = abs(y->width - FC_WIDTH_NORMAL);
	if (wx != wy)
		return wx - wy;
	if (x->weight != y->weight)
		return x->weight - y->weight;
	if (x->slant != y->slant)
		return x->slant - y->slant;
	return g_strcmp0(x->style, y->style);
}

static gint by_family(gconstpointer a, gconstpointer b)
{
	return g_utf8_collate((*(Family *const *)a)->name, (*(Family *const *)b)->name);
}

static void load_(void);
static void load(void)
{
	gint64 t0 = g_get_monotonic_time();
	load_();
	if (g_getenv("G4_FONTBOOK_TIMING"))
		g_printerr("fonts listed: %.0f ms (at %.0f ms)\n", (g_get_monotonic_time() - t0) / 1000.0, (g_get_monotonic_time() - started) / 1000.0);
}

static void load_(void)
{
	if (families)
		g_ptr_array_unref(families);
	if (by_name)
		g_hash_table_unref(by_name);
	if (sets)
		g_ptr_array_unref(sets);
	sets = g_ptr_array_new_with_free_func((GDestroyNotify)FcFontSetDestroy);
	families = g_ptr_array_new_with_free_func((GDestroyNotify)family_free);
	by_name = g_hash_table_new(g_str_hash, g_str_equal);
	off_load();
	FcPattern *p = FcPatternCreate();
	FcPatternAddBool(p, FC_SCALABLE, FcTrue);
	FcObjectSet *os = FcObjectSetBuild(FC_FAMILY, FC_STYLE, FC_FILE, FC_INDEX, FC_WEIGHT, FC_SLANT, FC_WIDTH, FC_SPACING, FC_LANG, FC_FULLNAME,
					   FC_POSTSCRIPT_NAME, FC_FONTFORMAT, FC_VARIABLE, FC_FONTVERSION, FC_CHARSET, NULL);
	FcFontSet *fs = FcFontList(NULL, p, os);
	for (int i = 0; fs && i < fs->nfont; i++)
		add_face(fs->fonts[i], FALSE);
	if (fs)
		g_ptr_array_add(sets, fs);
	FcObjectSetDestroy(os);
	FcPatternDestroy(p);
	/* Those turned off aren't in fontconfig's list: read from their files. */
	GHashTableIter it;
	gpointer path;
	g_hash_table_iter_init(&it, off_files);
	while (g_hash_table_iter_next(&it, &path, NULL)) {
		FcFontSet *set = FcFontSetCreate();
		FcFreeTypeQueryAll((const FcChar8 *)path, -1, NULL, NULL, set);
		for (int i = 0; i < set->nfont; i++)
			add_face(set->fonts[i], TRUE);
		g_ptr_array_add(sets, set);
	}
	g_ptr_array_sort(families, by_family);
	for (guint i = 0; i < families->len; i++)
		g_ptr_array_sort(((Family *)families->pdata[i])->faces, by_face);
}

GPtrArray *fonts_families(void)
{
	if (!families)
		load();
	return families;
}

Family *fonts_find(const char *family)
{
	fonts_families();
	return g_hash_table_lookup(by_name, family);
}

gboolean fonts_in(Family *f, int c)
{
	switch (c) {
	case COL_COMPUTER: return !f->user;
	case COL_USER: return f->user;
	case COL_ENGLISH: return f->english;
	case COL_MONO: return f->mono;
	}
	return c < COL_N || collection_has(c, f->name);
}

/* ---- Your own collections: a group for each in ~/.config/g4linux/font-collections, in order,
 *   [1]  Name=Headings  Families=Inter;Lato;
 * read once, written whole at each change (a few lines). ---- */

typedef struct {
	char *name;
	GPtrArray *families;       /* char*: family names */
} Collection;
static GPtrArray *collections;    /* Collection* */

static char *collections_file(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "font-collections", NULL);
}

static void collection_free(gpointer p)
{
	Collection *c = p;
	g_free(c->name);
	g_ptr_array_unref(c->families);
	g_free(c);
}

static void collections_load(void)
{
	if (collections)
		return;
	collections = g_ptr_array_new_with_free_func(collection_free);
	g_autofree char *path = collections_file();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
		return;
	g_auto(GStrv) groups = g_key_file_get_groups(k, NULL);
	for (char **g = groups; *g; g++) {
		g_autofree char *name = g_key_file_get_string(k, *g, "Name", NULL);
		if (!name || !*name)
			continue;
		Collection *c = g_new0(Collection, 1);
		c->name = g_steal_pointer(&name);
		c->families = g_ptr_array_new_with_free_func(g_free);
		g_auto(GStrv) fams = g_key_file_get_string_list(k, *g, "Families", NULL, NULL);
		for (char **f = fams; f && *f; f++)
			if (**f)
				g_ptr_array_add(c->families, g_strdup(*f));
		g_ptr_array_add(collections, c);
	}
}

static void collections_save(void)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	for (guint i = 0; i < collections->len; i++) {
		Collection *c = collections->pdata[i];
		char g[16];
		g_snprintf(g, sizeof g, "%u", i + 1);
		g_key_file_set_string(k, g, "Name", c->name);
		g_key_file_set_string_list(k, g, "Families", (const char *const *)c->families->pdata, c->families->len);
	}
	g_autofree char *path = collections_file(), *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_key_file_save_to_file(k, path, NULL);
}

static Collection *coll(int c)
{
	collections_load();
	return c >= COL_N && (guint)(c - COL_N) < collections->len ? collections->pdata[c - COL_N] : NULL;
}

int collections_count(void)
{
	collections_load();
	return (int)collections->len;
}

const char *collection_name(int c)
{
	if (c >= 0 && c < COL_N)
		return collection_names[c];
	Collection *k = coll(c);
	return k ? k->name : "";
}

int collection_new(void)
{
	collections_load();
	g_autofree char *name = NULL;
	for (int n = 1;; n++) {
		g_free(name);
		name = n == 1 ? g_strdup("New Collection") : g_strdup_printf("New Collection %d", n);
		gboolean taken = FALSE;
		for (guint i = 0; i < collections->len && !taken; i++)
			taken = !g_strcmp0(((Collection *)collections->pdata[i])->name, name);
		if (!taken)
			break;
	}
	Collection *c = g_new0(Collection, 1);
	c->name = g_steal_pointer(&name);
	c->families = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(collections, c);
	collections_save();
	return COL_N + (int)collections->len - 1;
}

gboolean collection_has(int c, const char *family)
{
	Collection *k = coll(c);
	for (guint i = 0; k && i < k->families->len; i++)
		if (!strcmp(k->families->pdata[i], family))
			return TRUE;
	return FALSE;
}

void collection_add(int c, const char *family)
{
	Collection *k = coll(c);
	if (!k || collection_has(c, family))
		return;
	g_ptr_array_add(k->families, g_strdup(family));
	collections_save();
}

void collection_remove(int c, const char *family)
{
	Collection *k = coll(c);
	for (guint i = 0; k && i < k->families->len; i++)
		if (!strcmp(k->families->pdata[i], family)) {
			g_ptr_array_remove_index(k->families, i);
			collections_save();
			return;
		}
}

void collection_rename(int c, const char *name)
{
	Collection *k = coll(c);
	if (!k || !name || !*name)
		return;
	g_free(k->name);
	k->name = g_strdup(name);
	collections_save();
}

void collection_delete(int c)
{
	if (!coll(c))
		return;
	g_ptr_array_remove_index(collections, (guint)(c - COL_N));
	collections_save();
}

int fonts_count(int c)
{
	int n = 0;
	GPtrArray *a = fonts_families();
	for (guint i = 0; i < a->len; i++)
		n += fonts_in(a->pdata[i], c);
	return n;
}

void fonts_changed(void (*cb)(void))
{
	listeners = g_list_append(listeners, cb);
}

/* fontconfig read again (its settings and the folders), and Pango told, so the new list
 * is drawn with; then whoever shows it. */
static void reload(void)
{
	FcInitReinitialize();
	pango_fc_font_map_config_changed(PANGO_FC_FONT_MAP(pango_cairo_font_map_get_default()));
	load();
	for (GList *l = listeners; l; l = l->next)
		((void (*)(void))l->data)();
}

/* ---- Turning off and on ---- */

gboolean fonts_protected(Family *f, char **why)
{
	/* the faces the desktop draws with: Settings' font, and those it's made of */
	GtkSettings *s = gtk_settings_get_default();
	char *ui = NULL;
	g_object_get(s, "gtk-font-name", &ui, NULL);
	PangoFontDescription *d = pango_font_description_from_string(ui ? ui : "Inter");
	const char *uifam = pango_font_description_get_family(d);
	const char *mine[] = {"Inter", "JetBrains Mono", "DejaVu Sans", "Noto Color Emoji", uifam};
	gboolean r = FALSE;
	for (guint i = 0; i < G_N_ELEMENTS(mine) && !r; i++)
		r = mine[i] && !g_ascii_strcasecmp(f->name, mine[i]);
	if (r && why)
		*why = g_strdup_printf("G4 Linux draws its menus, windows or symbols with \xe2\x80\x9c%s\xe2\x80\x9d, so it can\xe2\x80\x99t be turned off.", f->name);
	pango_font_description_free(d);
	g_free(ui);
	return r;
}

void fonts_set_enabled(Family *f, Face *only, gboolean on)
{
	if (!on && fonts_protected(f, NULL))
		return;
	for (guint i = 0; i < f->faces->len; i++) {
		Face *x = f->faces->pdata[i];
		if (only && x != only)
			continue;
		for (guint k = 0; k <= (x->also ? x->also->len : 0); k++) {
			const char *file = k ? x->also->pdata[k - 1] : x->file;
			if (on)
				g_hash_table_remove(off_files, file);
			else
				g_hash_table_add(off_files, g_strdup(file));
		}
	}
	off_save();
	reload();
}

/* ---- Installing and removing yours ---- */

typedef struct {
	void (*done)(gpointer);
	gpointer data;
} Job;

static void cached(GObject *src, GAsyncResult *res, gpointer u)
{
	Job *j = u;
	g_subprocess_wait_finish(G_SUBPROCESS(src), res, NULL);
	reload();
	if (j->done)
		j->done(j->data);
	g_free(j);
}

/* fc-cache on your folder (a moment), then read again. */
static void recache(void (*done)(gpointer), gpointer data)
{
	char *d = user_dir();
	Job *j = g_new0(Job, 1);
	j->done = done;
	j->data = data;
	GSubprocess *p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL, "fc-cache", d, NULL);
	g_free(d);
	if (p) {
		g_subprocess_wait_async(p, NULL, cached, j);
		g_object_unref(p);
	} else {
		reload();
		if (done)
			done(data);
		g_free(j);
	}
}

void fonts_install(char **paths, void (*done)(gpointer), gpointer data, char **bad)
{
	char *d = user_dir();
	g_mkdir_with_parents(d, 0755);
	GString *no = g_string_new(NULL);
	for (int i = 0; paths[i]; i++) {
		int count = 0;
		FcPattern *p = FcFreeTypeQuery((const FcChar8 *)paths[i], 0, NULL, &count);
		char *base = g_path_get_basename(paths[i]);
		if (!p) {
			g_string_append_printf(no, "%s%s", no->len ? ", " : "", base);
			g_free(base);
			continue;
		}
		FcPatternDestroy(p);
		char *to = g_build_filename(d, base, NULL);
		if (strcmp(paths[i], to)) {
			GFile *a = g_file_new_for_path(paths[i]), *b = g_file_new_for_path(to);
			if (!g_file_copy(a, b, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, NULL))
				g_string_append_printf(no, "%s%s", no->len ? ", " : "", base);
			g_object_unref(a);
			g_object_unref(b);
		}
		g_free(to);
		g_free(base);
	}
	g_free(d);
	char *bads = g_string_free(no, FALSE);
	if (bad && *bads)
		*bad = bads;
	else
		g_free(bads);
	recache(done, data);
}

gboolean fonts_remove(Family *f, char **err)
{
	if (!f->user) {
		if (err)
			*err = g_strdup("Only your own fonts can be removed.");
		return FALSE;
	}
	GHashTable *done = g_hash_table_new(g_str_hash, g_str_equal);
	gboolean ok = TRUE;
	for (guint i = 0; i < f->faces->len; i++) {
		Face *x = f->faces->pdata[i];
		for (guint k = 0; k <= (x->also ? x->also->len : 0); k++) {
			const char *path = k ? x->also->pdata[k - 1] : x->file;
			if (!is_user(path) || g_hash_table_contains(done, path))
				continue;
			g_hash_table_add(done, (gpointer)path);
			GFile *file = g_file_new_for_path(path);
			GError *e = NULL;
			if (!g_file_trash(file, NULL, &e) && !g_file_delete(file, NULL, NULL)) {
				ok = FALSE;
				if (err && !*err)
					*err = g_strdup(e ? e->message : "It couldn't be removed.");
			}
			g_clear_error(&e);
			g_hash_table_remove(off_files, path);
			g_object_unref(file);
		}
	}
	g_hash_table_unref(done);
	off_save();
	recache(NULL, NULL);
	return ok;
}

/* ---- A file opened, not installed ---- */

gboolean fonts_file_installed(const char *path)
{
	GPtrArray *a = fonts_families();
	char *base = g_path_get_basename(path);
	gboolean r = FALSE;
	for (guint i = 0; i < a->len && !r; i++) {
		Family *f = a->pdata[i];
		for (guint j = 0; j < f->faces->len && !r; j++) {
			char *b = g_path_get_basename(((Face *)f->faces->pdata[j])->file);
			r = !strcmp(b, base) || !strcmp(((Face *)f->faces->pdata[j])->file, path);
			g_free(b);
		}
	}
	g_free(base);
	return r;
}

Family *fonts_preview_file(const char *path)
{
	FcFontSet *set = FcFontSetCreate();
	FcFreeTypeQueryAll((const FcChar8 *)path, -1, NULL, NULL, set);
	if (!set->nfont) {
		FcFontSetDestroy(set);
		return NULL;
	}
	/* Pango draws it as one of this program's own fonts (no one else sees it). */
	FcConfigAppFontAddFile(NULL, (const FcChar8 *)path);
	if (!previewed)
		previewed = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_hash_table_add(previewed, g_strdup(path));
	pango_fc_font_map_config_changed(PANGO_FC_FONT_MAP(pango_cairo_font_map_get_default()));
	GPtrArray *keep = families;
	GHashTable *keep_names = by_name;
	families = g_ptr_array_new_with_free_func((GDestroyNotify)family_free);
	by_name = g_hash_table_new(g_str_hash, g_str_equal);
	looking = TRUE;
	for (int i = 0; i < set->nfont; i++)
		add_face(set->fonts[i], FALSE);
	looking = FALSE;      /* (the set kept for good: the window showing it may stay open) */
	Family *f = families->len ? families->pdata[0] : NULL;
	if (f) {
		g_ptr_array_sort(f->faces, by_face);
		g_ptr_array_steal_index(families, 0);   /* (kept by the caller) */
	}
	g_ptr_array_unref(families);
	g_hash_table_unref(by_name);
	families = keep;
	by_name = keep_names;
	return f;
}

/* ---- About a face ---- */

GArray *face_chars(Face *f)
{
	GArray *a = g_array_new(FALSE, FALSE, sizeof(gunichar));
	FcCharSet *cs = NULL;
	FcPattern *full = NULL;
	if (FcPatternGetCharSet(f->pat, FC_CHARSET, 0, &cs) != FcResultMatch) {
		/* (not asked for in the list, to keep it small: read from the file) */
		full = FcFreeTypeQuery((const FcChar8 *)f->file, (unsigned)f->index, NULL, NULL);
		if (!full || FcPatternGetCharSet(full, FC_CHARSET, 0, &cs) != FcResultMatch)
			cs = NULL;
	}
	if (cs) {
		FcChar32 map[FC_CHARSET_MAP_SIZE], next;
		for (FcChar32 base = FcCharSetFirstPage(cs, map, &next); base != FC_CHARSET_DONE; base = FcCharSetNextPage(cs, map, &next))
			for (int i = 0; i < FC_CHARSET_MAP_SIZE; i++)
				for (int b = 0; map[i] && b < 32; b++)
					if (map[i] & (1u << b)) {
						gunichar c = base + (FcChar32)i * 32 + (FcChar32)b;
						if (c > 0x20 && !(c >= 0x7f && c < 0xa0) && g_unichar_isdefined(c) && !g_unichar_iszerowidth(c))
							g_array_append_val(a, c);
					}
	}
	if (full)
		FcPatternDestroy(full);
	return a;
}

char *face_sfnt_name(Face *f, int id)
{
	static FT_Library lib;
	if (!lib && FT_Init_FreeType(&lib))
		return NULL;
	FT_Face ft;
	if (FT_New_Face(lib, f->file, f->index, &ft))
		return NULL;
	char *best = NULL;
	int rank = 0;
	FT_UInt n = FT_Get_Sfnt_Name_Count(ft);
	for (FT_UInt i = 0; i < n; i++) {
		FT_SfntName nm;
		if (FT_Get_Sfnt_Name(ft, i, &nm) || nm.name_id != id)
			continue;
		char *s = NULL;
		int r = 0;
		if (nm.platform_id == 3 && (nm.encoding_id == 1 || nm.encoding_id == 10)) {
			s = g_convert((const char *)nm.string, nm.string_len, "UTF-8", "UTF-16BE", NULL, NULL, NULL);
			r = nm.language_id == 0x409 ? 3 : 2;
		} else if (nm.platform_id == 1 && nm.encoding_id == 0) {
			s = g_convert((const char *)nm.string, nm.string_len, "UTF-8", "MACINTOSH", NULL, NULL, NULL);
			r = 1;
		}
		if (s && r > rank) {
			g_free(best);
			best = s;
			rank = r;
		} else
			g_free(s);
	}
	FT_Done_Face(ft);
	if (best)
		g_strstrip(best);
	return best;
}

static const struct {
	const char *code, *name;
} LANGS[] = {
	{"en", "English"}, {"mi", "M\xc4\x81ori"}, {"fr", "French"}, {"de", "German"}, {"es", "Spanish"}, {"it", "Italian"},
	{"pt", "Portuguese"}, {"nl", "Dutch"}, {"sv", "Swedish"}, {"da", "Danish"}, {"nb", "Norwegian"}, {"fi", "Finnish"},
	{"is", "Icelandic"}, {"pl", "Polish"}, {"cs", "Czech"}, {"hu", "Hungarian"}, {"ro", "Romanian"}, {"tr", "Turkish"},
	{"el", "Greek"}, {"ru", "Russian"}, {"uk", "Ukrainian"}, {"he", "Hebrew"}, {"ar", "Arabic"}, {"hi", "Hindi"},
	{"th", "Thai"}, {"vi", "Vietnamese"}, {"zh-cn", "Chinese (Simplified)"}, {"zh-tw", "Chinese (Traditional)"},
	{"ja", "Japanese"}, {"ko", "Korean"}, {"sm", "Samoan"}, {"to", "Tongan"},
};

char *face_languages(Face *f)
{
	FcLangSet *ls = NULL;
	if (FcPatternGetLangSet(f->pat, FC_LANG, 0, &ls) != FcResultMatch)
		return NULL;
	GString *s = g_string_new(NULL);
	for (guint i = 0; i < G_N_ELEMENTS(LANGS); i++)
		if (FcLangSetHasLang(ls, (const FcChar8 *)LANGS[i].code) == FcLangEqual)
			g_string_append_printf(s, "%s%s", s->len ? ", " : "", LANGS[i].name);
	FcStrSet *all = FcLangSetGetLangs(ls);
	FcStrList *l = FcStrListCreate(all);
	int n = 0;
	while (FcStrListNext(l))
		n++;
	FcStrListDone(l);
	FcStrSetDestroy(all);
	if (n > 12)
		g_string_append_printf(s, "%s%d languages in all", s->len ? "; " : "", n);
	return g_string_free(s, !s->len);
}
