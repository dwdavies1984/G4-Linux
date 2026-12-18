/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Import, from a camera's card or a phone that mounts as a disk (it has a DCIM folder),
 * or any folder: its pictures in a grid, those already in the library dimmed. "Import All
 * New Items" (or the chosen ones) copies them into ~/Pictures/Photos/YYYY/MM, by when
 * each was taken, keeping their times, and adds them to the library as one import.
 *
 * Already in the library means the same contents: a picture on the card the same size as
 * one in the library is hashed (MD5), and the library's too (once: the index keeps it).
 * Pictures of a size the library hasn't got can't be the same, so most aren't read whole.
 * The copying hashes as it goes, so what's imported needs no reading again.
 *
 * Cards are found in /proc/self/mounts (mounted under /media, /run/media or /mnt, with a
 * DCIM folder), watched without polling: the kernel marks that file when mounts change.
 */
#include "photos.h"
#include "db.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static GtkWidget *page, *head, *note, *btn_all, *btn_chosen, *bar, *cancel_btn, *progress;
static Grid *grid;
static GPtrArray *items;       /* Photo, owned */
static char *source, *source_name;
static GCancellable *cancel;
static gboolean busy;

/* ---- Cards ---- */

GPtrArray *import_cards(void)
{
	GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
	const char *test = g_getenv("G4_PHOTOS_CARDS");   /* (the tests': folders, by colons) */
	if (test) {
		g_auto(GStrv) v = g_strsplit(test, ":", -1);
		for (int i = 0; v[i]; i++)
			if (*v[i])
				g_ptr_array_add(a, g_strdup(v[i]));
		return a;
	}
	g_autofree char *text = NULL;
	if (!g_file_get_contents("/proc/self/mounts", &text, NULL, NULL))
		return a;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (int i = 0; lines[i]; i++) {
		g_auto(GStrv) f = g_strsplit(lines[i], " ", 4);
		if (g_strv_length(f) < 3)
			continue;
		/* (the mount point, with \040 for spaces) */
		g_autofree char *mp = g_strcompress(f[1]);
		if (!g_str_has_prefix(mp, "/media/") && !g_str_has_prefix(mp, "/run/media/") && !g_str_has_prefix(mp, "/mnt/"))
			continue;
		g_autofree char *dcim = g_build_filename(mp, "DCIM", NULL);
		if (g_file_test(dcim, G_FILE_TEST_IS_DIR))
			g_ptr_array_add(a, g_strdup(mp));
	}
	return a;
}

static void (*on_cards)(void);
static char *cards_were;

static char *cards_key(void)
{
	g_autoptr(GPtrArray) a = import_cards();
	g_ptr_array_add(a, NULL);
	return g_strjoinv("\n", (char **)a->pdata);
}

/* Something was mounted or unmounted (anything: a USB stick, a network share...): the
 * sidebar changes only if the cards did. */
static gboolean mounts_changed(GIOChannel *ch, GIOCondition c, gpointer u)
{
	(void)ch; (void)c; (void)u;
	char *now = cards_key();
	if (g_strcmp0(now, cards_were)) {
		g_free(cards_were);
		cards_were = now;
		if (on_cards)
			on_cards();
	} else
		g_free(now);
	return G_SOURCE_CONTINUE;
}

void import_watch(void (*changed)(void))
{
	on_cards = changed;
	cards_were = cards_key();
	if (g_getenv("G4_PHOTOS_CARDS"))
		return;   /* (the tests' own cards: nothing to watch) */
	int fd = open("/proc/self/mounts", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	GIOChannel *ch = g_io_channel_unix_new(fd);
	g_io_channel_set_close_on_unref(ch, TRUE);
	g_io_add_watch(ch, G_IO_PRI | G_IO_ERR, mounts_changed, NULL);
	g_io_channel_unref(ch);
}

/* ---- Reading a card ---- */

typedef struct {
	char *folder;
	GPtrArray *found;
} Read;

static void walk(const char *dir, GPtrArray *out, int depth)
{
	if (depth > 8)
		return;
	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d)
		return;
	const char *n;
	while ((n = g_dir_read_name(d))) {
		if (n[0] == '.')
			continue;
		char *p = g_build_filename(dir, n, NULL);
		GStatBuf st;
		if (g_stat(p, &st) == 0) {
			if (S_ISDIR(st.st_mode))
				walk(p, out, depth + 1);
			else if (S_ISREG(st.st_mode) && st.st_size > 0 && image_is_picture(n)) {
				Exif x;
				if (exif_read(p, &x)) {
					Photo *ph = photo_new();
					ph->path = p;
					p = NULL;
					ph->mtime = st.st_mtime;
					ph->size = st.st_size;
					ph->taken = x.taken ? x.taken : st.st_mtime;
					ph->orient = (guint8)x.orient;
					ph->w = x.orient >= 5 ? x.h : x.w;
					ph->h = x.orient >= 5 ? x.w : x.h;
					g_ptr_array_add(out, ph);
				}
			}
		}
		g_free(p);
	}
	g_dir_close(d);
}

static int by_taken(gconstpointer a, gconstpointer b)
{
	const Photo *x = *(Photo *const *)a, *y = *(Photo *const *)b;
	return (x->taken > y->taken) - (x->taken < y->taken);
}

/* Already in the library? Only those the same size as one there are read. */
static gboolean is_dupe(Db *d, const Photo *p)
{
	GArray *same = db_same_size(d, p->size);
	gboolean dupe = FALSE;
	if (same->len) {
		g_autofree char *mine = file_md5(p->path);
		for (guint i = 0; mine && i < same->len && !dupe; i++) {
			g_autofree char *theirs = db_hash(d, g_array_index(same, gint64, i));
			dupe = theirs && !strcmp(theirs, mine);
		}
	}
	g_array_unref(same);
	return dupe;
}

static void read_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src; (void)c;
	Read *r = data;
	r->found = g_ptr_array_new_with_free_func((GDestroyNotify)photo_free);
	g_autofree char *dcim = g_build_filename(r->folder, "DCIM", NULL);
	walk(g_file_test(dcim, G_FILE_TEST_IS_DIR) ? dcim : r->folder, r->found, 0);
	g_ptr_array_sort(r->found, by_taken);
	Db *d = db_thread_open();
	for (guint i = 0; d && i < r->found->len; i++) {
		Photo *p = r->found->pdata[i];
		p->dupe = is_dupe(d, p);
	}
	db_thread_close(d);
	g_task_return_boolean(t, TRUE);
}

static void read_free(Read *r)
{
	g_free(r->folder);
	if (r->found)
		g_ptr_array_unref(r->found);
	g_free(r);
}

static int count_new(void)
{
	int n = 0;
	for (guint i = 0; items && i < items->len; i++)
		n += !((Photo *)items->pdata[i])->dupe;
	return n;
}

static void update_buttons(void)
{
	int fresh = count_new();
	g_autoptr(GPtrArray) sel = grid_selection(grid);
	int chosen = 0;
	for (guint i = 0; i < sel->len; i++)
		chosen += !((Photo *)sel->pdata[i])->dupe;
	g_autofree char *a = g_strdup_printf("Import All New Items (%d)", fresh);
	g_autofree char *b = g_strdup_printf("Import %d Chosen", chosen);
	gtk_button_set_label(GTK_BUTTON(btn_all), a);
	gtk_button_set_label(GTK_BUTTON(btn_chosen), b);
	gtk_widget_set_sensitive(btn_all, fresh > 0 && !busy);
	gtk_widget_set_visible(btn_chosen, chosen > 0);
	gtk_widget_set_sensitive(btn_chosen, !busy);
	GdkWindow *w = gtk_widget_get_window(btn_all);
	if (g_getenv("G4_PHOTOS_TEST") && w && gtk_widget_get_mapped(btn_all)) {
		/* (where its button is, for the tests' click) */
		int ox, oy, x, y;
		GtkAllocation a;
		gdk_window_get_origin(gtk_widget_get_window(main_window), &ox, &oy);
		gtk_widget_translate_coordinates(btn_all, main_window, 0, 0, &x, &y);
		gtk_widget_get_allocation(btn_all, &a);
		g_printerr("g4-photos: import button at %d,%d (%d new)\n", ox + x + a.width / 2, oy + y + a.height / 2, fresh);
	}
}

static void show_items(void)
{
	int n = items ? (int)items->len : 0, fresh = count_new();
	g_autofree char *sub = !items ? g_strdup("Reading…")
			       : n == 0 ? g_strdup("No photos here")
			       : g_strdup_printf("%d Item%s, %d New", n, n == 1 ? "" : "s", fresh);
	grid_set(grid, items, G_SOURCE, source_name, sub);
	update_buttons();
	gtk_label_set_text(GTK_LABEL(note), n && !fresh ? "Everything here is in your library already." : "");
}

static void read_done(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)o; (void)u;
	Read *r = g_task_get_task_data(G_TASK(res));
	if (g_strcmp0(r->folder, source))
		return;   /* (another card since) */
	if (items)
		g_ptr_array_unref(items);
	items = g_ptr_array_ref(r->found);
	show_items();
}

void import_open(const char *folder)
{
	g_free(source);
	g_free(source_name);
	source = g_strdup(folder);
	/* A card's name: its folder's (a camera's EOS_DIGITAL, a phone's...). */
	g_autofree char *base = g_path_get_basename(folder);
	source_name = g_strdup(!strcmp(base, "DCIM") ? "Camera" : base);
	if (items)
		g_ptr_array_unref(items);
	items = NULL;
	show_items();
	Read *r = g_new0(Read, 1);
	r->folder = g_strdup(folder);
	GTask *t = g_task_new(NULL, NULL, read_done, NULL);
	g_task_set_task_data(t, r, (GDestroyNotify)read_free);
	g_task_run_in_thread(t, read_thread);
	g_object_unref(t);
}

/* ---- Importing ---- */

typedef struct {
	GPtrArray *photos;     /* Photo copies */
	char *source;
	gint64 import_id;
	int done, total, copied;
	char *error;
} Job;

static void job_free(Job *j)
{
	g_ptr_array_unref(j->photos);
	g_free(j->source);
	g_free(j->error);
	g_free(j);
}

/* Copies, hashing as it goes; the copy keeps the original's time. */
static char *copy_hashing(const char *from, const char *to, gint64 mtime, GCancellable *c, GError **err)
{
	int in = open(from, O_RDONLY | O_CLOEXEC);
	if (in < 0) {
		int e = errno;
		g_set_error_literal(err, G_IO_ERROR, g_io_error_from_errno(e), g_strerror(e));
		return NULL;
	}
	g_autofree char *part = g_strconcat(to, ".part", NULL);
	int out = open(part, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (out < 0) {
		int e = errno;
		close(in);
		g_set_error_literal(err, G_IO_ERROR, g_io_error_from_errno(e), g_strerror(e));
		return NULL;
	}
	GChecksum *sum = g_checksum_new(G_CHECKSUM_MD5);
	guint8 *buf = g_malloc(256 * 1024);
	gboolean ok = TRUE;
	for (;;) {
		if (g_cancellable_is_cancelled(c)) {
			ok = FALSE;
			break;
		}
		ssize_t n = read(in, buf, 256 * 1024);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			int e = errno;
			g_set_error_literal(err, G_IO_ERROR, g_io_error_from_errno(e), g_strerror(e));
			ok = FALSE;
			break;
		}
		if (n == 0)
			break;
		g_checksum_update(sum, buf, n);
		for (ssize_t w = 0; w < n;) {
			ssize_t k = write(out, buf + w, (size_t)(n - w));
			if (k < 0 && errno == EINTR)
				continue;
			if (k <= 0) {
				int e = errno;
				g_set_error_literal(err, G_IO_ERROR, g_io_error_from_errno(e), g_strerror(e));
				ok = FALSE;
				break;
			}
			w += k;
		}
		if (!ok)
			break;
	}
	g_free(buf);
	close(in);
	if (fsync(out) < 0 || close(out) < 0)
		ok = FALSE;
	if (ok) {
		struct timespec ts[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_sec = (time_t)mtime}};
		utimensat(AT_FDCWD, part, ts, 0);
		ok = g_rename(part, to) == 0;
	}
	if (!ok)
		g_remove(part);   /* only the copy made here */
	char *r = ok ? g_strdup(g_checksum_get_string(sum)) : NULL;
	g_checksum_free(sum);
	return r;
}

/* Where it goes: ~/Pictures/Photos/YYYY/MM/its name (with " 2"... if that's taken). */
static char *destination(const Photo *p)
{
	struct tm tm;
	time_t tt = (time_t)p->taken;
	localtime_r(&tt, &tm);
	g_autofree char *dir = g_strdup_printf("%s/Photos/%04d/%02d", library_root(), tm.tm_year + 1900, tm.tm_mon + 1);
	if (g_mkdir_with_parents(dir, 0755) < 0)
		return NULL;
	const char *name = photo_name(p);
	char *to = g_build_filename(dir, name, NULL);
	const char *dot = strrchr(name, '.');
	g_autofree char *stem = g_strndup(name, dot ? (gsize)(dot - name) : strlen(name));
	for (int n = 2; g_file_test(to, G_FILE_TEST_EXISTS) && n < 10000; n++) {
		g_free(to);
		g_autofree char *alt = g_strdup_printf("%s %d%s", stem, n, dot ? dot : "");
		to = g_build_filename(dir, alt, NULL);
	}
	return to;
}

typedef struct {
	int done, total;
} Step;

static gboolean step_shown(gpointer u)
{
	Step *s = u;
	if (s->total) {
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress), (double)s->done / s->total);
		g_autofree char *t = g_strdup_printf("Importing %d of %d…", MIN(s->done + 1, s->total), s->total);
		gtk_progress_bar_set_text(GTK_PROGRESS_BAR(progress), t);
	}
	g_free(s);
	return G_SOURCE_REMOVE;
}

static void import_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	Job *j = data;
	Db *d = db_thread_open();
	if (!d) {
		j->error = g_strdup("The library couldn’t be opened.");
		g_task_return_boolean(t, FALSE);
		return;
	}
	j->import_id = db_import_begin(d, j->source);
	for (guint i = 0; i < j->photos->len && !g_cancellable_is_cancelled(c); i++) {
		Photo *p = j->photos->pdata[i];
		Step *s = g_new(Step, 1);
		*s = (Step){(int)i, (int)j->photos->len};
		g_idle_add(step_shown, s);
		/* (still not in the library: two of the same on the card, or imported meanwhile) */
		if (is_dupe(d, p))
			continue;
		g_autofree char *to = destination(p);
		GError *err = NULL;
		g_autofree char *md5 = to ? copy_hashing(p->path, to, p->mtime, c, &err) : NULL;
		if (!md5) {
			if (!j->error && err)
				j->error = g_strdup_printf("%s: %s", photo_name(p), err->message);
			g_clear_error(&err);
			continue;
		}
		Exif x;
		GStatBuf st;
		if (exif_read(to, &x) && g_stat(to, &st) == 0) {
			db_put_full(d, to, (gint64)st.st_mtime, (gint64)st.st_size, &x, j->import_id, md5);
			j->copied++;
		}
	}
	db_import_end(d, j->import_id, j->copied);
	db_thread_close(d);
	g_task_return_boolean(t, TRUE);
}

static void import_done(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)o; (void)u;
	Job *j = g_task_get_task_data(G_TASK(res));
	busy = FALSE;
	gtk_widget_hide(bar);
	g_clear_object(&cancel);
	if (j->error) {
		g_autofree char *t = g_strdup_printf("Some couldn’t be imported. %s", j->error);
		gtk_label_set_text(GTK_LABEL(note), t);
	}
	/* Those now in the library: dimmed. */
	for (guint i = 0; items && i < items->len; i++)
		((Photo *)items->pdata[i])->dupe = TRUE;
	if (source)
		import_open(source);
	if (j->copied)
		window_after_import(j->import_id);
	else
		update_buttons();
}

static void start(gboolean chosen_only)
{
	if (busy || !items)
		return;
	g_autoptr(GPtrArray) sel = chosen_only ? grid_selection(grid) : NULL;
	GPtrArray *from = sel ? sel : items;
	Job *j = g_new0(Job, 1);
	j->photos = g_ptr_array_new_with_free_func((GDestroyNotify)photo_free);
	for (guint i = 0; i < from->len; i++) {
		const Photo *p = from->pdata[i];
		if (p->dupe)
			continue;
		Photo *c = photo_new();
		*c = *p;
		c->ref = 1;
		c->path = g_strdup(p->path);
		c->trash = NULL;
		g_ptr_array_add(j->photos, c);
	}
	if (!j->photos->len) {
		job_free(j);
		return;
	}
	j->source = g_strdup(source_name);
	j->total = (int)j->photos->len;
	busy = TRUE;
	cancel = g_cancellable_new();
	gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress), 0);
	gtk_widget_show_all(bar);
	update_buttons();
	GTask *t = g_task_new(NULL, cancel, import_done, NULL);
	g_task_set_task_data(t, j, (GDestroyNotify)job_free);
	g_task_run_in_thread(t, import_thread);
	g_object_unref(t);
}

static void on_all(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	start(FALSE);
}

static void on_chosen(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	start(TRUE);
}

static void on_cancel(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (cancel)
		g_cancellable_cancel(cancel);
}

static void sel_changed(Grid *g)
{
	(void)g;
	update_buttons();
}

static void on_folder(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Import From", GTK_WINDOW(main_window),
							       GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "Choose", "Cancel");
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *f = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
		if (f)
			import_open(f);
	}
	g_object_unref(fc);
}

GtkWidget *import_page(void)
{
	if (page)
		return page;
	page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(head), "import-bar");
	GtkWidget *other = gtk_button_new_with_label("Other Folder…");
	gtk_widget_set_tooltip_text(other, "Import from a folder that isn’t a camera’s card");
	g_signal_connect(other, "clicked", G_CALLBACK(on_folder), NULL);
	gtk_box_pack_start(GTK_BOX(head), other, FALSE, FALSE, 0);
	note = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(note), 0);
	gtk_label_set_ellipsize(GTK_LABEL(note), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	gtk_box_pack_start(GTK_BOX(head), note, TRUE, TRUE, 0);
	btn_all = gtk_button_new_with_label("Import All New Items");
	gtk_style_context_add_class(gtk_widget_get_style_context(btn_all), "suggested-action");
	g_signal_connect(btn_all, "clicked", G_CALLBACK(on_all), NULL);
	btn_chosen = gtk_button_new_with_label("Import Chosen");
	g_signal_connect(btn_chosen, "clicked", G_CALLBACK(on_chosen), NULL);
	gtk_widget_set_no_show_all(btn_chosen, TRUE);
	gtk_box_pack_end(GTK_BOX(head), btn_all, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(head), btn_chosen, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(page), head, FALSE, FALSE, 0);
	bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "import-bar");
	progress = gtk_progress_bar_new();
	gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(progress), TRUE);
	gtk_widget_set_valign(progress, GTK_ALIGN_CENTER);
	cancel_btn = gtk_button_new_with_label("Stop");
	g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel), NULL);
	gtk_box_pack_start(GTK_BOX(bar), progress, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(bar), cancel_btn, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(bar, TRUE);
	gtk_box_pack_start(GTK_BOX(page), bar, FALSE, FALSE, 0);
	grid = grid_new();
	GridCalls calls = {.changed = sel_changed};
	grid_set_calls(grid, &calls);
	gtk_box_pack_start(GTK_BOX(page), grid_widget(grid), TRUE, TRUE, 0);
	return page;
}
