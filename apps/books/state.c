/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What Books keeps: where you are in each book, how far through it, its bookmarks, when
 * you last opened it; and the reader's look (font, size, theme, justified, pages or
 * scrolling). ~/.local/share/g4linux/books/books.ini, written when it changes. */
#include "books.h"
#include <string.h>

static GKeyFile *kf;
static char *kf_path;
static Look look;
static gboolean scrolling;

static char *group(const char *key)
{
	/* (a key file's group names can't hold [ or ]) */
	char *g = g_strconcat("book ", key, NULL);
	for (char *p = g; *p; p++)
		if (*p == '[' || *p == ']' || (unsigned char)*p < 32)
			*p = '_';
	return g;
}

void state_load(void)
{
	if (kf)
		return;
	kf = g_key_file_new();
	kf_path = g_build_filename(g_get_user_data_dir(), "g4linux", "books", "books.ini", NULL);
	g_key_file_load_from_file(kf, kf_path, G_KEY_FILE_NONE, NULL);
	char *f = g_key_file_get_string(kf, "Look", "Font", NULL);
	look.font = f ? f : g_strdup("P052");
	GError *e = NULL;
	int v = g_key_file_get_integer(kf, "Look", "Size", &e);
	look.size = e ? 18 : CLAMP(v, 12, 36);
	g_clear_error(&e);
	look.theme = CLAMP(g_key_file_get_integer(kf, "Look", "Theme", NULL), 0, N_THEMES - 1);
	gboolean j = g_key_file_get_boolean(kf, "Look", "Justify", &e);
	look.justify = e ? TRUE : j;
	g_clear_error(&e);
	scrolling = g_key_file_get_boolean(kf, "Look", "Scrolling", NULL);
}

void state_save(void)
{
	if (!kf)
		return;
	char *dir = g_path_get_dirname(kf_path);
	g_mkdir_with_parents(dir, 0700);
	g_free(dir);
	g_key_file_save_to_file(kf, kf_path, NULL);
}

Look *state_look(void)
{
	state_load();
	return &look;
}

void state_look_changed(void)
{
	g_key_file_set_string(kf, "Look", "Font", look.font);
	g_key_file_set_integer(kf, "Look", "Size", look.size);
	g_key_file_set_integer(kf, "Look", "Theme", look.theme);
	g_key_file_set_boolean(kf, "Look", "Justify", look.justify);
	g_key_file_set_boolean(kf, "Look", "Scrolling", scrolling);
	state_save();
}

gboolean state_scrolling(void)
{
	state_load();
	return scrolling;
}

void state_set_scrolling(gboolean on)
{
	scrolling = on;
	state_look_changed();
}

gboolean state_place(const char *key, Place *p)
{
	state_load();
	char *g = group(key);
	gboolean have = g_key_file_has_key(kf, g, "Chapter", NULL);
	if (have) {
		p->chapter = g_key_file_get_integer(kf, g, "Chapter", NULL);
		p->block = g_key_file_get_integer(kf, g, "Block", NULL);
		p->offset = g_key_file_get_integer(kf, g, "Offset", NULL);
	}
	g_free(g);
	return have;
}

void state_set_place(const char *key, Place p, double progress)
{
	state_load();
	char *g = group(key);
	g_key_file_set_integer(kf, g, "Chapter", p.chapter);
	g_key_file_set_integer(kf, g, "Block", p.block);
	g_key_file_set_integer(kf, g, "Offset", p.offset);
	g_key_file_set_double(kf, g, "Progress", progress);
	g_key_file_set_int64(kf, g, "Opened", g_get_real_time() / G_USEC_PER_SEC);
	g_free(g);
	state_save();
}

double state_progress(const char *key)
{
	state_load();
	char *g = group(key);
	double v = g_key_file_get_double(kf, g, "Progress", NULL);
	g_free(g);
	return v;
}

gint64 state_opened(const char *key)
{
	state_load();
	char *g = group(key);
	gint64 v = g_key_file_get_int64(kf, g, "Opened", NULL);
	g_free(g);
	return v;
}

GArray *state_bookmarks(const char *key)
{
	state_load();
	GArray *a = g_array_new(FALSE, FALSE, sizeof(Place));
	char *g = group(key);
	char **list = g_key_file_get_string_list(kf, g, "Bookmarks", NULL, NULL);
	for (char **m = list; m && *m; m++) {
		Place p;
		if (sscanf(*m, "%d:%d:%d", &p.chapter, &p.block, &p.offset) == 3)
			g_array_append_val(a, p);
	}
	g_strfreev(list);
	g_free(g);
	return a;
}

void state_set_bookmarks(const char *key, GArray *marks)
{
	state_load();
	char *g = group(key);
	GPtrArray *s = g_ptr_array_new_with_free_func(g_free);
	for (guint i = 0; i < marks->len; i++) {
		Place *p = &g_array_index(marks, Place, i);
		g_ptr_array_add(s, g_strdup_printf("%d:%d:%d", p->chapter, p->block, p->offset));
	}
	g_key_file_set_string_list(kf, g, "Bookmarks", (const char *const *)s->pdata, s->len);
	g_ptr_array_unref(s);
	g_free(g);
	state_save();
}

/* A book's own identifier (the same book, moved or renamed, keeps its place), or its path. */
char *book_key(const char *path, EBook *b)
{
	if (b && b->id && *b->id)
		return g_strconcat("id:", b->id, NULL);
	return g_strconcat("path:", path, NULL);
}
