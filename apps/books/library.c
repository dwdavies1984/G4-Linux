/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The library, as Catalina's Books: what's in ~/Books (EPUBs and PDFs, in folders too),
 * by their covers. Reading Now: the book you're reading, with how far through you are,
 * and those you read lately. Library: All Books, Books, PDFs, or by author, sorted by
 * when you last read them, their titles or their authors.
 *
 * Each book's title, author and cover are read once, in a thread, and kept
 * (~/.cache/g4linux/books: library.ini and the covers, as PNGs); a book read again only
 * when its file changes. ~/Books is watched: what's put there shows up. */
#include "books.h"
#include "g4menu.h"
#include "g4glass.h"
#include "g4frame.h"
#include <glib/gstdio.h>
#include <string.h>

#define COVER_H 180      /* a cover on the shelf */
#define HERO_H 300       /* Reading Now's */

typedef struct {
	char *path, *title, *author, *key, *cover_png;
	gboolean pdf;
	gint64 mtime;
	GdkPixbuf *cover;
} Book;

enum { V_ALL, V_BOOKS, V_PDFS, V_AUTHORS };
enum { S_RECENT, S_TITLE, S_AUTHOR };

static GtkWidget *win, *stack, *seg_now, *seg_lib, *search, *side, *grid, *grid_sw, *authors, *authors_sw, *now_box, *sort_btn, *empty, *content_title;
static GPtrArray *books;           /* Book* */
static int view, sort_by;
static char *author_filter;
static GFileMonitor *monitor;
static guint rescan_id;
static GKeyFile *cache;
static char *cache_dir, *cache_path;
static gboolean scanning;

static char *books_dir(void)
{
	return g_build_filename(g_get_home_dir(), "Books", NULL);
}

static void book_free(Book *b)
{
	g_free(b->path);
	g_free(b->title);
	g_free(b->author);
	g_free(b->key);
	g_free(b->cover_png);
	g_clear_object(&b->cover);
	g_free(b);
}

/* ---- Reading the books (in a thread) ---- */

static char *cover_file(const char *path)
{
	char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, path, -1);
	char *f = g_strdup_printf("%s/covers/%s.png", cache_dir, md5);
	g_free(md5);
	return f;
}

/* A book with no cover: its title on a plain board (made once, kept as its PNG). */
static GdkPixbuf *plain_cover(const char *title, const char *author, gboolean pdf)
{
	int w = 160, h = 240;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cairo_t *cr = cairo_create(s);
	guint hash = g_str_hash(title);
	double hue[][3] = {{.36, .47, .62}, {.55, .33, .3}, {.3, .5, .4}, {.45, .38, .55}, {.6, .5, .3}};
	double *c = hue[hash % 5];
	cairo_set_source_rgb(cr, pdf ? .93 : c[0], pdf ? .93 : c[1], pdf ? .94 : c[2]);
	cairo_paint(cr);
	PangoLayout *pl = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string("P052 Bold 17px");
	pango_layout_set_font_description(pl, fd);
	pango_font_description_free(fd);
	pango_layout_set_width(pl, (w - 28) * PANGO_SCALE);
	pango_layout_set_wrap(pl, PANGO_WRAP_WORD_CHAR);
	pango_layout_set_alignment(pl, PANGO_ALIGN_CENTER);
	pango_layout_set_text(pl, title, -1);
	cairo_set_source_rgb(cr, pdf ? .2 : 1, pdf ? .2 : 1, pdf ? .22 : 1);
	cairo_move_to(cr, 14, 40);
	pango_cairo_show_layout(cr, pl);
	if (author) {
		fd = pango_font_description_from_string("P052 13px");
		pango_layout_set_font_description(pl, fd);
		pango_font_description_free(fd);
		pango_layout_set_text(pl, author, -1);
		cairo_move_to(cr, 14, h - 50);
		pango_cairo_show_layout(cr, pl);
	}
	g_object_unref(pl);
	cairo_destroy(cr);
	GdkPixbuf *pb = gdk_pixbuf_get_from_surface(s, 0, 0, w, h);
	cairo_surface_destroy(s);
	return pb;
}

typedef struct {
	char *path, *title, *author, *key, *cover_png;
	gboolean pdf;
	gint64 mtime;
} Found;

static void found_free(Found *f)
{
	g_free(f->path);
	g_free(f->title);
	g_free(f->author);
	g_free(f->key);
	g_free(f->cover_png);
	g_free(f);
}

static void read_one(Found *f)
{
	char *png = cover_file(f->path);
	if (f->pdf) {
		char *base = g_path_get_basename(f->path);
		char *dot = strrchr(base, '.');
		if (dot)
			*dot = 0;
		f->title = base;
		f->key = g_strconcat("path:", f->path, NULL);
		/* its first page, by mutool, if there's one */
		char *h = g_strdup_printf("%d", 240);
		const char *argv[] = {"mutool", "draw", "-q", "-o", png, "-h", h, f->path, "1", NULL};
		int st = 1;
		g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL, &st,
			     NULL);
		g_free(h);
		if (st != 0 || !g_file_test(png, G_FILE_TEST_EXISTS)) {
			GdkPixbuf *pb = plain_cover(f->title, NULL, TRUE);
			gdk_pixbuf_save(pb, png, "png", NULL, NULL);
			g_object_unref(pb);
		}
	} else {
		EBook *b = epub_open(f->path, FALSE, NULL);
		f->title = g_strdup(b ? b->title : f->path);
		f->author = b && b->author ? g_strdup(b->author) : NULL;
		f->key = book_key(f->path, b);
		epub_free(b);
		GdkPixbuf *pb = epub_cover(f->path, 240);
		if (!pb)
			pb = plain_cover(f->title, f->author, FALSE);
		gdk_pixbuf_save(pb, png, "png", NULL, NULL);
		g_object_unref(pb);
	}
	f->cover_png = png;
}

static void scan_dir(const char *dir, int depth, GPtrArray *out)
{
	GDir *d = g_dir_open(dir, 0, NULL);
	const char *n;
	while (d && (n = g_dir_read_name(d))) {
		if (n[0] == '.')
			continue;
		char *p = g_build_filename(dir, n, NULL);
		if (g_file_test(p, G_FILE_TEST_IS_DIR)) {
			if (depth < 3)
				scan_dir(p, depth + 1, out);
			g_free(p);
			continue;
		}
		char *low = g_ascii_strdown(n, -1);
		if (g_str_has_suffix(low, ".epub") || g_str_has_suffix(low, ".pdf")) {
			Found *f = g_new0(Found, 1);
			f->path = p;
			f->pdf = g_str_has_suffix(low, ".pdf");
			GStatBuf st;
			f->mtime = g_stat(p, &st) == 0 ? (gint64)st.st_mtime : 0;
			g_ptr_array_add(out, f);
		} else
			g_free(p);
		g_free(low);
	}
	if (d)
		g_dir_close(d);
}

/* In the thread: every book in ~/Books; those the cache doesn't know (or that changed)
 * read for their title, author and cover. */
static void scan_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	(void)c;
	GKeyFile *known = data;
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)found_free);
	char *dir = books_dir();
	scan_dir(dir, 0, out);
	g_free(dir);
	for (guint i = 0; i < out->len; i++) {
		Found *f = out->pdata[i];
		gint64 m = g_key_file_get_int64(known, f->path, "MTime", NULL);
		char *png = cover_file(f->path);
		if (m == f->mtime && g_file_test(png, G_FILE_TEST_EXISTS)) {
			f->title = g_key_file_get_string(known, f->path, "Title", NULL);
			f->author = g_key_file_get_string(known, f->path, "Author", NULL);
			f->key = g_key_file_get_string(known, f->path, "Key", NULL);
			f->cover_png = png;
			if (f->title && f->key)
				continue;
		} else
			g_free(png);
		g_clear_pointer(&f->title, g_free);
		g_clear_pointer(&f->author, g_free);
		g_clear_pointer(&f->key, g_free);
		g_clear_pointer(&f->cover_png, g_free);
		read_one(f);
	}
	g_task_return_pointer(t, out, (GDestroyNotify)g_ptr_array_unref);
}

static void fill(void);

static void scan_done(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)src;
	(void)u;
	scanning = FALSE;
	GPtrArray *out = g_task_propagate_pointer(G_TASK(res), NULL);
	if (!out)
		return;
	g_ptr_array_set_size(books, 0);
	GKeyFile *fresh = g_key_file_new();
	for (guint i = 0; i < out->len; i++) {
		Found *f = out->pdata[i];
		Book *b = g_new0(Book, 1);
		b->path = g_strdup(f->path);
		b->title = g_strdup(f->title);
		b->author = g_strdup(f->author);
		b->key = g_strdup(f->key);
		b->cover_png = g_strdup(f->cover_png);
		b->pdf = f->pdf;
		b->mtime = f->mtime;
		b->cover = b->cover_png ? gdk_pixbuf_new_from_file_at_scale(b->cover_png, -1, COVER_H, TRUE, NULL) : NULL;
		g_ptr_array_add(books, b);
		g_key_file_set_int64(fresh, f->path, "MTime", f->mtime);
		g_key_file_set_string(fresh, f->path, "Title", f->title ? f->title : "");
		if (f->author)
			g_key_file_set_string(fresh, f->path, "Author", f->author);
		g_key_file_set_string(fresh, f->path, "Key", f->key ? f->key : "");
	}
	g_ptr_array_unref(out);
	g_key_file_save_to_file(fresh, cache_path, NULL);
	g_key_file_unref(cache);
	cache = fresh;
	fill();
}

/* The books as they were last time, from the cache: the shelf at once, before ~/Books is
 * looked at again. */
static void load_cached(void)
{
	gsize n = 0;
	char **groups = g_key_file_get_groups(cache, &n);
	for (gsize i = 0; i < n; i++) {
		const char *path = groups[i];
		char *png = cover_file(path);
		char *title = g_key_file_get_string(cache, path, "Title", NULL), *key = g_key_file_get_string(cache, path, "Key", NULL);
		if (title && key && g_file_test(path, G_FILE_TEST_EXISTS)) {
			Book *b = g_new0(Book, 1);
			b->path = g_strdup(path);
			b->title = title;
			b->key = key;
			b->author = g_key_file_get_string(cache, path, "Author", NULL);
			b->mtime = g_key_file_get_int64(cache, path, "MTime", NULL);
			char *low = g_ascii_strdown(path, -1);
			b->pdf = g_str_has_suffix(low, ".pdf");
			g_free(low);
			if (g_file_test(png, G_FILE_TEST_EXISTS)) {
				b->cover_png = png;
				png = NULL;
				b->cover = gdk_pixbuf_new_from_file_at_scale(b->cover_png, -1, COVER_H, TRUE, NULL);
			}
			g_ptr_array_add(books, b);
		} else {
			g_free(title);
			g_free(key);
		}
		g_free(png);
	}
	g_strfreev(groups);
}

static void rescan(void)
{
	if (scanning)
		return;
	scanning = TRUE;
	GTask *t = g_task_new(NULL, NULL, scan_done, NULL);
	g_task_set_task_data(t, g_key_file_ref(cache), (GDestroyNotify)g_key_file_unref);
	g_task_run_in_thread(t, scan_thread);
	g_object_unref(t);
}

static gboolean rescan_later(gpointer u)
{
	(void)u;
	rescan_id = 0;
	rescan();
	return G_SOURCE_REMOVE;
}

static void on_dir_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, gpointer u)
{
	(void)m;
	(void)f;
	(void)o;
	(void)u;
	if (e == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT || e == G_FILE_MONITOR_EVENT_DELETED || e == G_FILE_MONITOR_EVENT_CREATED ||
	    e == G_FILE_MONITOR_EVENT_MOVED_IN || e == G_FILE_MONITOR_EVENT_MOVED_OUT || e == G_FILE_MONITOR_EVENT_RENAMED) {
		if (rescan_id)
			g_source_remove(rescan_id);
		rescan_id = g_timeout_add(600, rescan_later, NULL);   /* (once, after a copy settles) */
	}
}

/* ---- Showing them ---- */

static void open_book(Book *b)
{
	if (b->pdf) {
		const char *argv[] = {"g4-pictures", b->path, NULL};   /* (its path is absolute) */
		g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
	} else
		reader_open(b->path);
}

static void on_continue(GtkButton *btn, Book *b)
{
	(void)btn;
	open_book(b);
}

static char *progress_text(Book *b)
{
	gint64 opened = state_opened(b->key);
	double p = state_progress(b->key);
	if (b->pdf && !opened)
		return g_strdup("PDF");
	if (!opened)
		return g_strdup("NEW");
	if (p >= .995)
		return g_strdup("FINISHED");
	return g_strdup_printf("%d%%", (int)(p * 100 + .5));
}

static GtkWidget *cover_image(Book *b, int height)
{
	GdkPixbuf *pb = b->cover;
	if (height != COVER_H && b->cover_png)
		pb = gdk_pixbuf_new_from_file_at_scale(b->cover_png, -1, height, TRUE, NULL);
	GtkWidget *img = pb ? gtk_image_new_from_pixbuf(pb) : gtk_image_new();
	if (pb && pb != b->cover)
		g_object_unref(pb);
	add_class(img, "cover");
	return img;
}

static gboolean on_tile_press(GtkWidget *w, GdkEventButton *e, Book *b);

static GtkWidget *tile(Book *b)
{
	GtkWidget *ev = gtk_event_box_new();
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_container_add(GTK_CONTAINER(ev), v);
	GtkWidget *holder = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_size_request(holder, 130, COVER_H);
	gtk_widget_set_valign(holder, GTK_ALIGN_END);
	GtkWidget *img = cover_image(b, COVER_H);
	gtk_widget_set_valign(img, GTK_ALIGN_END);
	gtk_widget_set_halign(img, GTK_ALIGN_START);   /* (its shadow round the picture, not the cell) */
	gtk_box_pack_end(GTK_BOX(holder), img, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), holder, FALSE, FALSE, 0);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	char *pt = progress_text(b);
	GtkWidget *badge = gtk_label_new(pt);
	add_class(badge, strcmp(pt, "NEW") ? "muted" : "badge");
	g_free(pt);
	gtk_box_pack_start(GTK_BOX(row), badge, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), row, FALSE, FALSE, 0);
	GtkWidget *t = gtk_label_new(b->title);
	add_class(t, "tile-title");
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(t), 16);
	gtk_box_pack_start(GTK_BOX(v), t, FALSE, FALSE, 0);
	if (b->author) {
		GtkWidget *a = gtk_label_new(b->author);
		add_class(a, "tile-author");
		gtk_label_set_xalign(GTK_LABEL(a), 0);
		gtk_label_set_ellipsize(GTK_LABEL(a), PANGO_ELLIPSIZE_END);
		gtk_label_set_max_width_chars(GTK_LABEL(a), 16);
		gtk_box_pack_start(GTK_BOX(v), a, FALSE, FALSE, 0);
	}
	gtk_widget_set_tooltip_text(ev, b->title);
	g_signal_connect(ev, "button-press-event", G_CALLBACK(on_tile_press), b);
	return ev;
}

static void on_show_in_files(GtkMenuItem *m, Book *b)
{
	(void)m;
	const char *argv[] = {"g4-files", b->path, NULL};
	g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
}

static void on_open_item(GtkMenuItem *m, Book *b)
{
	(void)m;
	open_book(b);
}

static void on_trash_item(GtkMenuItem *m, Book *b)
{
	(void)m;
	GFile *f = g_file_new_for_path(b->path);
	g_file_trash(f, NULL, NULL);    /* (the folder's watch takes it off the shelf) */
	g_object_unref(f);
}

static gboolean destroy_later(gpointer m)
{
	gtk_widget_destroy(m);
	g_object_unref(m);
	return G_SOURCE_REMOVE;
}

static void on_menu_done(GtkWidget *m, gpointer u)
{
	(void)u;
	g_idle_add(destroy_later, g_object_ref(m));   /* (not at once: the item's own handler runs after) */
}

static gboolean on_tile_press(GtkWidget *w, GdkEventButton *e, Book *b)
{
	if (e->button == 1 && e->type == GDK_2BUTTON_PRESS) {
		open_book(b);
		return TRUE;
	}
	if (e->button == 3 && e->type == GDK_BUTTON_PRESS) {
		GtkWidget *menu = gtk_menu_new();
		const char *labels[] = {"Open", "Show in Files", NULL, "Move to Trash"};
		GCallback cbs[] = {G_CALLBACK(on_open_item), G_CALLBACK(on_show_in_files), NULL, G_CALLBACK(on_trash_item)};
		for (int i = 0; i < 4; i++) {
			GtkWidget *mi = labels[i] ? gtk_menu_item_new_with_label(labels[i]) : gtk_separator_menu_item_new();
			if (cbs[i])
				g_signal_connect(mi, "activate", cbs[i], b);
			gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
		}
		gtk_widget_show_all(menu);
		gtk_menu_attach_to_widget(GTK_MENU(menu), w, NULL);
		g_signal_connect(menu, "deactivate", G_CALLBACK(on_menu_done), NULL);
		gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)e);
		return TRUE;
	}
	return FALSE;
}

static gint cmp_books(gconstpointer pa, gconstpointer pb)
{
	const Book *a = *(Book *const *)pa, *b = *(Book *const *)pb;
	if (sort_by == S_RECENT) {
		gint64 x = state_opened(a->key), y = state_opened(b->key);
		if (x != y)
			return x > y ? -1 : 1;
	} else if (sort_by == S_AUTHOR) {
		int r = g_utf8_collate(a->author ? a->author : "~", b->author ? b->author : "~");
		if (r)
			return r;
	}
	return g_utf8_collate(a->title ? a->title : "", b->title ? b->title : "");
}

static gboolean wanted(Book *b)
{
	if (view == V_BOOKS && b->pdf)
		return FALSE;
	if (view == V_PDFS && !b->pdf)
		return FALSE;
	if (view == V_AUTHORS && author_filter && strcmp(b->author ? b->author : "Unknown Author", author_filter))
		return FALSE;
	const char *q = gtk_entry_get_text(GTK_ENTRY(search));
	if (*q) {
		char *fq = g_utf8_casefold(q, -1), *ft = g_utf8_casefold(b->title ? b->title : "", -1),
		     *fa = g_utf8_casefold(b->author ? b->author : "", -1);
		gboolean yes = strstr(ft, fq) || strstr(fa, fq);
		g_free(fq);
		g_free(ft);
		g_free(fa);
		return yes;
	}
	return TRUE;
}

static void clear(GtkWidget *c)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(c));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
}

static void on_author_row(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb;
	(void)u;
	g_free(author_filter);
	author_filter = g_strdup(g_object_get_data(G_OBJECT(row), "author"));
	fill();
}

static gint cmp_names(gconstpointer a, gconstpointer b)
{
	return g_utf8_collate(*(const char *const *)a, *(const char *const *)b);
}

static void fill_authors(void)
{
	clear(authors);
	GHashTable *count = g_hash_table_new(g_str_hash, g_str_equal);
	GPtrArray *names = g_ptr_array_new();
	for (guint i = 0; i < books->len; i++) {
		Book *b = books->pdata[i];
		const char *a = b->author ? b->author : "Unknown Author";
		if (!g_hash_table_contains(count, a))
			g_ptr_array_add(names, (gpointer)a);
		g_hash_table_insert(count, (gpointer)a, GINT_TO_POINTER(GPOINTER_TO_INT(g_hash_table_lookup(count, a)) + 1));
	}
	g_ptr_array_sort(names, cmp_names);
	for (guint i = 0; i < names->len; i++) {
		const char *a = names->pdata[i];
		GtkWidget *row = gtk_list_box_row_new(), *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		GtkWidget *l = gtk_label_new(a), *n = gtk_label_new(NULL);
		char cnt[16];
		snprintf(cnt, sizeof cnt, "%d", GPOINTER_TO_INT(g_hash_table_lookup(count, a)));
		gtk_label_set_text(GTK_LABEL(n), cnt);
		add_class(n, "muted");
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_box_pack_start(GTK_BOX(h), l, TRUE, TRUE, 0);
		gtk_box_pack_end(GTK_BOX(h), n, FALSE, FALSE, 0);
		gtk_widget_set_margin_start(h, 12);
		gtk_widget_set_margin_end(h, 12);
		gtk_widget_set_margin_top(h, 6);
		gtk_widget_set_margin_bottom(h, 6);
		gtk_container_add(GTK_CONTAINER(row), h);
		g_object_set_data_full(G_OBJECT(row), "author", g_strdup(a), g_free);
		gtk_list_box_insert(GTK_LIST_BOX(authors), row, -1);
	}
	g_ptr_array_unref(names);
	g_hash_table_unref(count);
	gtk_widget_show_all(authors);
}

/* Reading Now: the book you're reading, large, and those read lately. */
static void fill_now(void)
{
	clear(now_box);
	GPtrArray *recent = g_ptr_array_new();
	for (guint i = 0; i < books->len; i++)
		if (state_opened(((Book *)books->pdata[i])->key))
			g_ptr_array_add(recent, books->pdata[i]);
	int keep = sort_by;
	sort_by = S_RECENT;
	g_ptr_array_sort(recent, cmp_books);
	sort_by = keep;
	Book *cur = NULL;
	for (guint i = 0; i < recent->len && !cur; i++)
		if (state_progress(((Book *)recent->pdata[i])->key) < .995)
			cur = recent->pdata[i];
	if (!cur && books->len)
		cur = books->pdata[0];
	if (!cur) {
		GtkWidget *l = gtk_label_new("Put EPUB books and PDFs in the Books folder in your home folder, and they appear here.");
		add_class(l, "muted");
		gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
		gtk_widget_set_margin_top(l, 80);
		gtk_box_pack_start(GTK_BOX(now_box), l, FALSE, FALSE, 0);
	} else {
		GtkWidget *hero = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 28);
		gtk_widget_set_margin_start(hero, 40);
		gtk_widget_set_margin_top(hero, 26);
		GtkWidget *big = cover_image(cur, HERO_H);
		gtk_widget_set_valign(big, GTK_ALIGN_START);
		gtk_box_pack_start(GTK_BOX(hero), big, FALSE, FALSE, 0);
		GtkWidget *info = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
		gtk_widget_set_valign(info, GTK_ALIGN_CENTER);
		GtkWidget *k = gtk_label_new(state_opened(cur->key) ? "CONTINUE READING" : "START READING");
		add_class(k, "muted");
		gtk_label_set_xalign(GTK_LABEL(k), 0);
		gtk_box_pack_start(GTK_BOX(info), k, FALSE, FALSE, 0);
		GtkWidget *t = gtk_label_new(cur->title);
		add_class(t, "hero-title");
		gtk_label_set_xalign(GTK_LABEL(t), 0);
		gtk_label_set_line_wrap(GTK_LABEL(t), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(t), 30);
		gtk_box_pack_start(GTK_BOX(info), t, FALSE, FALSE, 0);
		if (cur->author) {
			GtkWidget *a = gtk_label_new(cur->author);
			add_class(a, "hero-author");
			gtk_label_set_xalign(GTK_LABEL(a), 0);
			gtk_box_pack_start(GTK_BOX(info), a, FALSE, FALSE, 0);
		}
		double p = state_progress(cur->key);
		GtkWidget *bar = gtk_progress_bar_new();
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), p);
		gtk_widget_set_size_request(bar, 260, -1);
		gtk_widget_set_margin_top(bar, 10);
		gtk_box_pack_start(GTK_BOX(info), bar, FALSE, FALSE, 0);
		char *pt = g_strdup_printf("%d%% read", (int)(p * 100 + .5));
		GtkWidget *pl = gtk_label_new(pt);
		g_free(pt);
		add_class(pl, "muted");
		gtk_label_set_xalign(GTK_LABEL(pl), 0);
		gtk_box_pack_start(GTK_BOX(info), pl, FALSE, FALSE, 0);
		GtkWidget *go = gtk_button_new_with_label(state_opened(cur->key) ? "Continue" : "Read");
		add_class(go, "continue");
		gtk_widget_set_halign(go, GTK_ALIGN_START);
		gtk_widget_set_margin_top(go, 8);
		g_signal_connect(go, "clicked", G_CALLBACK(on_continue), cur);
		gtk_box_pack_start(GTK_BOX(info), go, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(hero), info, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(now_box), hero, FALSE, FALSE, 0);
		if (recent->len > 1) {
			GtkWidget *h = gtk_label_new("Recent");
			add_class(h, "heading");
			gtk_label_set_xalign(GTK_LABEL(h), 0);
			gtk_widget_set_margin_start(h, 40);
			gtk_widget_set_margin_top(h, 30);
			gtk_box_pack_start(GTK_BOX(now_box), h, FALSE, FALSE, 0);
			GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 22);
			gtk_widget_set_margin_start(row, 40);
			gtk_widget_set_margin_top(row, 10);
			for (guint i = 0, n = 0; i < recent->len && n < 6; i++) {
				if (recent->pdata[i] == cur)
					continue;
				gtk_box_pack_start(GTK_BOX(row), tile(recent->pdata[i]), FALSE, FALSE, 0);
				n++;
			}
			gtk_box_pack_start(GTK_BOX(now_box), row, FALSE, FALSE, 0);
		}
	}
	g_ptr_array_unref(recent);
	gtk_widget_show_all(now_box);
}

static void fill(void)
{
	if (!win)
		return;
	clear(grid);
	GPtrArray *shown = g_ptr_array_new();
	for (guint i = 0; i < books->len; i++)
		if (wanted(books->pdata[i]))
			g_ptr_array_add(shown, books->pdata[i]);
	g_ptr_array_sort(shown, cmp_books);
	for (guint i = 0; i < shown->len; i++)
		gtk_flow_box_insert(GTK_FLOW_BOX(grid), tile(shown->pdata[i]), -1);
	gboolean list_authors = view == V_AUTHORS && !author_filter;
	gtk_widget_set_visible(authors_sw, list_authors);
	gtk_widget_set_visible(grid_sw, !list_authors);
	if (list_authors)
		fill_authors();
	const char *titles[] = {"All Books", "Books", "PDFs", "Authors"};
	gtk_label_set_text(GTK_LABEL(content_title), view == V_AUTHORS && author_filter ? author_filter : titles[view]);
	gtk_widget_set_visible(empty, !books->len && !scanning);
	gtk_widget_show_all(grid);
	g_ptr_array_unref(shown);
	fill_now();
}

void library_refresh(void)
{
	if (win)
		fill();
}

static void on_side(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb;
	(void)u;
	if (!row)
		return;
	int v = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "view"));
	if (v == view && !author_filter)
		return;          /* (a click both selects and activates: once is enough) */
	view = v;
	g_clear_pointer(&author_filter, g_free);
	fill();
}

static void on_seg(GtkToggleButton *b, gpointer u)
{
	(void)u;
	static gboolean busy;
	if (busy)
		return;
	busy = TRUE;
	gboolean now = GTK_WIDGET(b) == seg_now;
	if (!gtk_toggle_button_get_active(b))
		gtk_toggle_button_set_active(b, TRUE);     /* (clicking the one that's on leaves it on) */
	else {
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(now ? seg_lib : seg_now), FALSE);
		gtk_stack_set_visible_child_name(GTK_STACK(stack), now ? "now" : "library");
	}
	busy = FALSE;
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)e;
	(void)u;
	if (*gtk_entry_get_text(GTK_ENTRY(search)))
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(seg_lib), TRUE);
	fill();
}

static void on_sort_item(GtkMenuItem *m, gpointer u)
{
	(void)m;
	sort_by = GPOINTER_TO_INT(u);
	const char *names[] = {"Sort By Recent", "Sort By Title", "Sort By Author"};
	gtk_button_set_label(GTK_BUTTON(sort_btn), names[sort_by]);
	fill();
}

static void on_sort(GtkButton *b, gpointer u)
{
	(void)u;
	GtkWidget *menu = gtk_menu_new();
	const char *names[] = {"Recent", "Title", "Author"};
	for (int i = 0; i < 3; i++) {
		GtkWidget *mi = gtk_check_menu_item_new_with_label(names[i]);
		gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(mi), TRUE);
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), sort_by == i);
		g_signal_connect(mi, "activate", G_CALLBACK(on_sort_item), GINT_TO_POINTER(i));
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	}
	gtk_widget_show_all(menu);
	gtk_menu_attach_to_widget(GTK_MENU(menu), GTK_WIDGET(b), NULL);
	g_signal_connect(menu, "deactivate", G_CALLBACK(on_menu_done), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_EAST, GDK_GRAVITY_NORTH_EAST, NULL);
}

static void on_show_folder(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	char *d = books_dir();
	const char *argv[] = {"g4-files", d, NULL};
	g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
	g_free(d);
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w;
	(void)u;
	win = NULL;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w;
	(void)u;
	if ((e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)) && e->keyval == GDK_KEY_f) {
		gtk_widget_grab_focus(search);
		return TRUE;
	}
	return FALSE;
}

static GtkWidget *side_row(const char *glyph, const char *label, int v)
{
	GtkWidget *row = gtk_list_box_row_new(), *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *g = glyph_new(glyph, 18);
	add_class(g, "tile");
	gtk_box_pack_start(GTK_BOX(h), g, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), gtk_label_new(label), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(row), h);
	g_object_set_data(G_OBJECT(row), "view", GINT_TO_POINTER(v));
	return row;
}

static void on_side_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	if (!before && !gtk_list_box_row_get_header(row)) {
		GtkWidget *h = gtk_label_new("Library");
		add_class(h, "g4-sidebar-heading");
		gtk_label_set_xalign(GTK_LABEL(h), 0);
		gtk_list_box_row_set_header(row, h);
	}
}

/* ---- The menu bar's menus (g4menu.h): Books' own (app.*), the library window's (win.*); a book's window
 * has its own (reader.c), and what one hasn't is dimmed there ---- */

static void a_library(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; library_show(); }
static void w_find(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(search); }
static void w_close(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; if (win) gtk_window_close(GTK_WINDOW(win)); }
static void w_folder(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_show_folder(NULL, NULL); }

static const GActionEntry win_actions[] = {
	{"find", w_find, NULL, NULL, NULL, {0}}, {"close", w_close, NULL, NULL, NULL, {0}},
	{"show-folder", w_folder, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Books", NULL, NULL},
	{"Hide Books", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Books", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"Show Books Folder", "win.show-folder", NULL}, {"-", NULL, NULL}, {"Close", "win.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL}, {"Find", "win.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"Library", "app.library", "<Primary>l"}, {"-", NULL, NULL},
	{"Bigger", "win.bigger", "<Primary>plus"}, {"Smaller", "win.smaller", "<Primary>minus"},
	{"Go", NULL, NULL},
	{"Next Page", "win.next-page", "Right"}, {"Previous Page", "win.previous-page", "Left"},
	{"Beginning", "win.beginning", "Home"}, {"-", NULL, NULL}, {"Bookmark", "win.bookmark", "<Primary>d"},
};

void books_menus_install(void)
{
	static const GActionEntry app_actions[] = {{"library", a_library, NULL, NULL, NULL, {0}}};
	g_action_map_add_action_entries(G_ACTION_MAP(app), app_actions, G_N_ELEMENTS(app_actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
}

void library_show(void)
{
	if (win) {
		gtk_window_present(GTK_WINDOW(win));
		return;
	}
	if (!books) {
		books = g_ptr_array_new_with_free_func((GDestroyNotify)book_free);
		cache_dir = g_build_filename(g_get_user_cache_dir(), "g4linux", "books", NULL);
		char *covers = g_build_filename(cache_dir, "covers", NULL);
		g_mkdir_with_parents(covers, 0700);
		g_free(covers);
		cache_path = g_build_filename(cache_dir, "library.ini", NULL);
		cache = g_key_file_new();
		g_key_file_load_from_file(cache, cache_path, G_KEY_FILE_NONE, NULL);
		char *d = books_dir();
		g_mkdir_with_parents(d, 0755);
		GFile *f = g_file_new_for_path(d);
		monitor = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
		if (monitor)
			g_signal_connect(monitor, "changed", G_CALLBACK(on_dir_changed), NULL);
		g_object_unref(f);
		g_free(d);
		load_cached();
	}
	win = gtk_application_window_new(app);
	g_action_map_add_action_entries(G_ACTION_MAP(win), win_actions, G_N_ELEMENTS(win_actions), NULL);
	add_class(win, "g4-books");
	gtk_window_set_title(GTK_WINDOW(win), "Books");
	gtk_window_set_default_size(GTK_WINDOW(win), 940, 620);
	g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), v);
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	add_class(bar, "g4-toolbar");
	gtk_box_pack_start(GTK_BOX(v), bar, FALSE, FALSE, 0);
	/* (room for the lights: no title bar, they sit at this row's left; g4frame.h) */
	GtkWidget *lights = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_size_request(lights, 62, -1);
	gtk_box_pack_start(GTK_BOX(bar), lights, FALSE, FALSE, 0);
	GtkWidget *seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(seg, "linked");
	add_class(seg, "g4-segmented");
	seg_now = gtk_toggle_button_new_with_label("Reading Now");
	seg_lib = gtk_toggle_button_new_with_label("Library");
	gtk_box_pack_start(GTK_BOX(seg), seg_now, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(seg), seg_lib, FALSE, FALSE, 0);
	gtk_widget_set_valign(seg, GTK_ALIGN_CENTER);
	gtk_box_set_center_widget(GTK_BOX(bar), seg);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_widget_set_size_request(search, 200, -1);
	gtk_widget_set_valign(search, GTK_ALIGN_CENTER);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_end(GTK_BOX(bar), search, FALSE, FALSE, 0);

	stack = gtk_stack_new();
	gtk_box_pack_start(GTK_BOX(v), stack, TRUE, TRUE, 0);
	GtkWidget *now_sw = gtk_scrolled_window_new(NULL, NULL);
	add_class(now_sw, "content");
	now_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(now_sw), now_box);
	gtk_stack_add_named(GTK_STACK(stack), now_sw, "now");

	GtkWidget *lib = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_stack_add_named(GTK_STACK(stack), lib, "library");
	side = gtk_list_box_new();
	add_class(side, "g4-sidebar");
	gtk_widget_set_size_request(side, 180, -1);
	gtk_list_box_set_header_func(GTK_LIST_BOX(side), on_side_header, NULL, NULL);
	gtk_list_box_insert(GTK_LIST_BOX(side), side_row("books", "All Books", V_ALL), -1);
	gtk_list_box_insert(GTK_LIST_BOX(side), side_row("book", "Books", V_BOOKS), -1);
	gtk_list_box_insert(GTK_LIST_BOX(side), side_row("pdf", "PDFs", V_PDFS), -1);
	gtk_list_box_insert(GTK_LIST_BOX(side), side_row("person", "Authors", V_AUTHORS), -1);
	g_signal_connect(side, "row-selected", G_CALLBACK(on_side), NULL);
	g_signal_connect(side, "row-activated", G_CALLBACK(on_side), NULL);   /* (Authors again: the list of them) */
	gtk_box_pack_start(GTK_BOX(lib), side, FALSE, FALSE, 0);
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(right, "content");
	add_class(right, "g4-content");
	gtk_box_pack_start(GTK_BOX(lib), right, TRUE, TRUE, 0);
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_margin_start(head, 24);
	gtk_widget_set_margin_end(head, 14);
	gtk_widget_set_margin_top(head, 10);
	content_title = gtk_label_new("All Books");
	add_class(content_title, "heading");
	gtk_box_pack_start(GTK_BOX(head), content_title, FALSE, FALSE, 0);
	sort_btn = gtk_button_new_with_label("Sort By Recent");
	add_class(sort_btn, "sortby");
	g_signal_connect(sort_btn, "clicked", G_CALLBACK(on_sort), NULL);
	gtk_box_pack_end(GTK_BOX(head), sort_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(right), head, FALSE, FALSE, 0);
	grid_sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(grid_sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	grid = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(grid), GTK_SELECTION_NONE);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(grid), TRUE);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(grid), 26);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(grid), 22);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(grid), 12);
	gtk_widget_set_valign(grid, GTK_ALIGN_START);
	gtk_widget_set_margin_start(grid, 24);
	gtk_widget_set_margin_end(grid, 24);
	gtk_widget_set_margin_top(grid, 12);
	gtk_container_add(GTK_CONTAINER(grid_sw), grid);
	gtk_box_pack_start(GTK_BOX(right), grid_sw, TRUE, TRUE, 0);
	authors_sw = gtk_scrolled_window_new(NULL, NULL);
	authors = gtk_list_box_new();
	gtk_widget_set_margin_start(authors, 12);
	gtk_widget_set_margin_end(authors, 14);
	g_signal_connect(authors, "row-activated", G_CALLBACK(on_author_row), NULL);
	gtk_container_add(GTK_CONTAINER(authors_sw), authors);
	gtk_box_pack_start(GTK_BOX(right), authors_sw, TRUE, TRUE, 0);
	empty = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_set_valign(empty, GTK_ALIGN_START);
	gtk_widget_set_margin_top(empty, 60);
	GtkWidget *el = gtk_label_new("Put EPUB books and PDFs in the Books folder in your home folder.");
	add_class(el, "muted");
	gtk_box_pack_start(GTK_BOX(empty), el, FALSE, FALSE, 0);
	GtkWidget *eb = gtk_button_new_with_label("Show Books Folder");
	gtk_widget_set_halign(eb, GTK_ALIGN_CENTER);
	g_signal_connect(eb, "clicked", G_CALLBACK(on_show_folder), NULL);
	gtk_box_pack_start(GTK_BOX(empty), eb, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(right), empty, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(empty, TRUE);
	gtk_widget_show_all(empty);

	g_signal_connect(seg_now, "toggled", G_CALLBACK(on_seg), NULL);
	g_signal_connect(seg_lib, "toggled", G_CALLBACK(on_seg), NULL);
	/* Frosted glass behind the sidebar (g4glass.h); no title bar, the lights in the toolbar's row (g4frame.h) */
	g4_glass_attach(GTK_WINDOW(win), side);
	g4_frame_integrate(GTK_WINDOW(win), bar, 38);
	gtk_widget_show_all(win);
	gtk_widget_hide(authors_sw);
	/* Reading Now first when you're reading something, else the shelf */
	gboolean reading = FALSE;
	for (guint i = 0; i < books->len && !reading; i++)
		reading = state_opened(((Book *)books->pdata[i])->key) > 0;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(reading ? seg_now : seg_lib), TRUE);
	gtk_list_box_select_row(GTK_LIST_BOX(side), gtk_list_box_get_row_at_index(GTK_LIST_BOX(side), 0));
	fill();
	rescan();
}
