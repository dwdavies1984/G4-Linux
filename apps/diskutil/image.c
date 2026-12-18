/* SPDX-License-Identifier: GPL-2.0-or-later */
/* image.c: disk images. New Image makes one from a disk or volume (a copy of every byte,
 * .img, or .iso from a disc), read through udisks's OpenForBackup (polkit asks), or from
 * a folder: a CD or DVD master (.iso, made by xorriso) or a Linux disk image (.img, ext4,
 * made by mke2fs), both as the person using Disk Utility, needing no password. Open
 * Image attaches an .iso or .img read-only through udisks and mounts what's on it; Eject
 * detaches it again. Also the file chooser the other tasks use. */
#include "diskutil.h"
#include <errno.h>
#include <fcntl.h>
#include <gio/gunixfdlist.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- Choosing files ---- */

char *choose_file(const char *title, GtkFileChooserAction action, const char *suggest)
{
#ifdef TEST_HOOKS
	/* Tests and screenshots give the file instead of choosing it. */
	const char *env = action == GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER ? "G4_DISKUTIL_TEST_FOLDER"
			: action == GTK_FILE_CHOOSER_ACTION_SAVE ? "G4_DISKUTIL_TEST_SAVE" : "G4_DISKUTIL_TEST_IMAGE";
	if (g_getenv(env))
		return g_strdup(g_getenv(env));
#endif
	GtkWidget *d = gtk_file_chooser_dialog_new(title, main_window(), action, "Cancel", GTK_RESPONSE_CANCEL,
						   action == GTK_FILE_CHOOSER_ACTION_SAVE ? "Save" : "Choose", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	if (action == GTK_FILE_CHOOSER_ACTION_OPEN) {
		GtkFileFilter *f = gtk_file_filter_new();
		gtk_file_filter_set_name(f, "Disk images (.iso, .img)");
		const char *pats[] = {"*.iso", "*.ISO", "*.img", "*.IMG", "*.cdr", "*.raw", "*.bin"};
		for (guint i = 0; i < G_N_ELEMENTS(pats); i++)
			gtk_file_filter_add_pattern(f, pats[i]);
		gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), f);
		GtkFileFilter *all = gtk_file_filter_new();
		gtk_file_filter_set_name(all, "All files");
		gtk_file_filter_add_pattern(all, "*");
		gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), all);
	}
	if (suggest)
		gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d), suggest);
	gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
	char *file = NULL;
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT)
		file = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
	gtk_widget_destroy(d);
	return file;
}

static char *default_folder(void)
{
	const char *desk = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
	return g_strdup(desk && g_file_test(desk, G_FILE_TEST_IS_DIR) ? desk : g_get_home_dir());
}

/* ---- New Image ---- */

typedef struct {
	Sheet *sheet;
	GtkWidget *name, *where, *format;
	gboolean folder;
	char *key, *path, *src_name, *src_dir, *out;
	guint64 size;
	gboolean optical, was_mounted, ok;
	/* The copy */
	GCancellable *cancel;
	volatile gint done_mb;   /* copied so far, in MB (read by the progress tick) */
	guint tick;
	int in_fd;
	char *error;
	GSubprocess *proc;
	gboolean tool_eof, tool_exited, tool_ok;   /* both ends of the tool seen: then it's done */
} NewImage;

static void ni_free(NewImage *n)
{
	if (n->tick)
		g_source_remove(n->tick);
	g_free(n->key);
	g_free(n->path);
	g_free(n->src_name);
	g_free(n->src_dir);
	g_free(n->out);
	g_free(n->error);
	g_clear_object(&n->cancel);
	g_clear_object(&n->proc);
	g_free(n);
}

static void ni_finish(NewImage *n, gboolean ok, const char *why)
{
	if (n->tick) {
		g_source_remove(n->tick);
		n->tick = 0;
	}
	if (n->was_mounted && n->path)
		mount_volume_path(n->path, NULL, NULL);
	if (ok) {
		g_autofree char *base = g_path_get_basename(n->out);
		g_autofree char *size = NULL;
		GStatBuf st;
		if (!g_stat(n->out, &st))
			size = fmt_size((guint64)st.st_size);
		sheet_log(n->sheet, "Saved %s%s%s%s.", n->out, size ? " (" : "", size ? size : "", size ? ")" : "");
		g_autofree char *dir = g_path_get_dirname(n->out);
		g_autofree char *t = g_strdup_printf("“%s” is saved in %s. Click Done to continue.", base, dir);
		sheet_done(n->sheet, TRUE, "The image is made.", t);
	} else {
		if (n->out)
			g_unlink(n->out);
		if (why) {
			sheet_log(n->sheet, "It failed: %s", why);
			sheet_done(n->sheet, FALSE, "The image couldn't be made.", why);
			sheet_show_details(n->sheet, TRUE);
		} else
			sheet_done(n->sheet, FALSE, "Making the image was stopped.", "Nothing was saved.");
	}
	model_refresh();
	ni_free(n);
}

/* From a disk: every byte, through the file udisks opened for us, in a thread. */
static void copy_thread(GTask *task, gpointer src, gpointer data, GCancellable *cancel)
{
	(void)src;
	NewImage *n = data;
	int out = g_open(n->out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (out < 0) {
		g_task_return_new_error(task, G_IO_ERROR, g_io_error_from_errno(errno), "Can't save %s: %s", n->out, g_strerror(errno));
		return;
	}
	const gsize CH = 1024 * 1024;
	char *buf = g_malloc(CH);
	gint64 total = 0;
	for (;;) {
		if (g_cancellable_is_cancelled(cancel)) {
			g_free(buf);
			close(out);
			g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Stopped");
			return;
		}
		ssize_t r = read(n->in_fd, buf, CH);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			int e = errno;
			g_free(buf);
			close(out);
			g_task_return_new_error(task, G_IO_ERROR, g_io_error_from_errno(e), "The disk couldn't be read %" G_GINT64_FORMAT " MB in: %s",
						total / 1000000, g_strerror(e));
			return;
		}
		if (r == 0)
			break;
		for (ssize_t w = 0; w < r;) {
			ssize_t k = write(out, buf + w, (size_t)(r - w));
			if (k < 0 && errno == EINTR)
				continue;
			if (k <= 0) {
				int e = errno;
				g_free(buf);
				close(out);
				g_task_return_new_error(task, G_IO_ERROR, g_io_error_from_errno(e), "Can't save %s: %s", n->out,
							k < 0 ? g_strerror(e) : "the disk is full");
				return;
			}
			w += k;
		}
		total += r;
		g_atomic_int_set(&n->done_mb, (gint)(total / 1000000));
	}
	g_free(buf);
	if (fsync(out) || close(out)) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "Can't finish saving %s", n->out);
		return;
	}
	g_task_return_boolean(task, TRUE);
}

static gboolean copy_tick(gpointer u)
{
	NewImage *n = u;
	guint64 d = (guint64)g_atomic_int_get(&n->done_mb) * 1000000;
	g_autofree char *a = fmt_size(d), *b = fmt_size(n->size);
	g_autofree char *t = g_strdup_printf("Copying: %s of %s", a, b);
	sheet_set_progress(n->sheet, n->size ? (double)d / n->size : -1, t);
	return G_SOURCE_CONTINUE;
}

static void on_copied(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)src;
	NewImage *n = u;
	g_autoptr(GError) e = NULL;
	gboolean ok = g_task_propagate_boolean(G_TASK(res), &e);
	close(n->in_fd);
	n->in_fd = -1;
	ni_finish(n, ok, ok || g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED) ? NULL : e->message);
}

static void on_opened(GObject *src, GAsyncResult *res, gpointer u)
{
	NewImage *n = u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) handle = NULL;
	g_autoptr(GUnixFDList) fds = NULL;
	if (!udisks_block_call_open_for_backup_finish(UDISKS_BLOCK(src), &handle, &fds, res, &e)) {
		g_autofree char *why = udisks_error(e);
		ni_finish(n, FALSE, why);
		return;
	}
	n->in_fd = g_unix_fd_list_get(fds, g_variant_get_handle(handle), &e);
	if (n->in_fd < 0) {
		ni_finish(n, FALSE, e ? e->message : "The disk couldn't be opened.");
		return;
	}
	sheet_log(n->sheet, "Copying every byte of “%s” to %s.", n->src_name, n->out);
	n->tick = g_timeout_add(250, copy_tick, n);
	GTask *t = g_task_new(NULL, n->cancel, on_copied, n);
	g_task_set_task_data(t, n, NULL);
	g_task_run_in_thread(t, copy_thread);
	g_object_unref(t);
}

static void disk_unmounted(gboolean ok, const char *why, gpointer u)
{
	NewImage *n = u;
	if (!ok) {
		ni_finish(n, FALSE, why);
		return;
	}
	UDisksObject *o = udisks_client_peek_object(model_client(), n->path);
	UDisksBlock *b = o ? udisks_object_peek_block(o) : NULL;
	if (!b) {
		ni_finish(n, FALSE, "The disk has gone: is it still plugged in?");
		return;
	}
	set_proxy_timeout(b);
	sheet_set_progress(n->sheet, -1, "Waiting for permission");
	udisks_block_call_open_for_backup(b, no_options(), NULL, NULL, on_opened, n);
}

/* From a folder: xorriso or mke2fs, as us. */
static void on_tool_line(GObject *src, GAsyncResult *res, gpointer u);

static void read_tool(NewImage *n, GDataInputStream *in)
{
	g_data_input_stream_read_line_async(in, G_PRIORITY_DEFAULT, n->cancel, on_tool_line, n);
}

static void tool_finished(NewImage *n)
{
	if (!n->tool_eof || !n->tool_exited)
		return;
	if (g_cancellable_is_cancelled(n->cancel))
		ni_finish(n, FALSE, NULL);
	else
		ni_finish(n, n->tool_ok, n->tool_ok ? NULL : "The image couldn't be written: see the details.");
}

static void on_tool_line(GObject *src, GAsyncResult *res, gpointer u)
{
	NewImage *n = u;
	g_autofree char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(src), res, NULL, NULL);
	if (!line) {
		g_object_unref(src);
		n->tool_eof = TRUE;
		tool_finished(n);
		return;
	}
	double pct;
	const char *up = strstr(line, "UPDATE :");
	if (up && sscanf(up + 8, " %lf%% done", &pct) == 1)
		sheet_set_progress(n->sheet, pct / 100, "Writing the image");
	else if (*line)
		sheet_log(n->sheet, "%s", line);
	read_tool(n, G_DATA_INPUT_STREAM(src));
}

static void on_tool_done(GObject *src, GAsyncResult *res, gpointer u)
{
	NewImage *n = u;
	g_autoptr(GError) e = NULL;
	n->tool_ok = g_subprocess_wait_check_finish(G_SUBPROCESS(src), res, &e);
	n->tool_exited = TRUE;
	tool_finished(n);
}

static const char *find_program(const char *name)
{
	static char path[256];
	static const char *const dirs[] = {"/usr/bin", "/usr/sbin", "/bin", "/sbin"};
	for (guint i = 0; i < G_N_ELEMENTS(dirs); i++) {
		g_snprintf(path, sizeof path, "%s/%s", dirs[i], name);
		if (g_file_test(path, G_FILE_TEST_IS_EXECUTABLE))
			return path;
	}
	return NULL;
}

static guint64 folder_size(const char *dir)
{
	guint64 total = 0;
	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d)
		return 0;
	const char *e;
	while ((e = g_dir_read_name(d))) {
		g_autofree char *p = g_build_filename(dir, e, NULL);
		GStatBuf st;
		if (g_lstat(p, &st))
			continue;
		if (S_ISDIR(st.st_mode))
			total += folder_size(p) + 4096;
		else
			total += ((guint64)st.st_size + 4095) / 4096 * 4096;
	}
	g_dir_close(d);
	return total;
}

static void make_from_folder(NewImage *n, gboolean iso, const char *label)
{
	g_autoptr(GPtrArray) a = g_ptr_array_new_with_free_func(g_free);
	if (iso) {
		const char *x = find_program("xorriso");
		if (!x) {
			ni_finish(n, FALSE, "xorriso isn't installed.");
			return;
		}
		/* ISO 9660 with Rock Ridge (Linux, Mac OS X) and Joliet (Windows) names */
		g_ptr_array_add(a, g_strdup(x));
		g_ptr_array_add(a, g_strdup("-as"));
		g_ptr_array_add(a, g_strdup("mkisofs"));
		g_ptr_array_add(a, g_strdup("-r"));
		g_ptr_array_add(a, g_strdup("-J"));
		g_ptr_array_add(a, g_strdup("-joliet-long"));
		g_ptr_array_add(a, g_strdup("-V"));
		g_ptr_array_add(a, g_strndup(label, 32));
		g_ptr_array_add(a, g_strdup("-o"));
		/* (No "--": to xorriso it ends -as mkisofs. The folder's path is absolute, from the
		 * chooser, so it can't be taken for an option.) */
		g_ptr_array_add(a, g_strdup(n->out));
		g_ptr_array_add(a, g_strdup(n->src_dir));
	} else {
		const char *m = find_program("mke2fs");
		if (!m) {
			ni_finish(n, FALSE, "mke2fs isn't installed.");
			return;
		}
		/* Room for what's there and a fifth more, and the file system's own needs */
		guint64 kb = (folder_size(n->src_dir) * 6 / 5) / 1024 + 16 * 1024;
		g_ptr_array_add(a, g_strdup(m));
		g_ptr_array_add(a, g_strdup("-q"));
		g_ptr_array_add(a, g_strdup("-F"));
		g_ptr_array_add(a, g_strdup("-t"));
		g_ptr_array_add(a, g_strdup("ext4"));
		g_ptr_array_add(a, g_strdup("-L"));
		g_ptr_array_add(a, g_strndup(label, 16));
		g_ptr_array_add(a, g_strdup("-d"));
		g_ptr_array_add(a, g_strdup(n->src_dir));
		g_ptr_array_add(a, g_strdup(n->out));
		g_ptr_array_add(a, g_strdup_printf("%" G_GUINT64_FORMAT "k", kb));
	}
	g_ptr_array_add(a, NULL);
	g_autoptr(GError) e = NULL;
	n->proc = g_subprocess_newv((const char *const *)a->pdata, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, &e);
	if (!n->proc) {
		ni_finish(n, FALSE, e->message);
		return;
	}
	sheet_set_progress(n->sheet, iso ? 0 : -1, "Writing the image");
	read_tool(n, g_data_input_stream_new(g_subprocess_get_stdout_pipe(n->proc)));
	g_subprocess_wait_check_async(n->proc, NULL, on_tool_done, n);
}

static void stop(Sheet *s, gpointer u)
{
	(void)s;
	NewImage *n = u;
	g_cancellable_cancel(n->cancel);
	if (n->proc)
		g_subprocess_force_exit(n->proc);
}

static void on_save(Sheet *s, gpointer u)
{
	NewImage *n = u;
	g_autofree char *dir = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(n->where));
	if (!dir)
		dir = default_folder();
	const char *name = gtk_entry_get_text(GTK_ENTRY(n->name));
	gboolean iso = n->folder ? !g_strcmp0(gtk_combo_box_get_active_id(GTK_COMBO_BOX(n->format)), "iso") : n->optical;
	g_autofree char *clean = g_strdelimit(g_strstrip(g_strdup(*name ? name : "Untitled")), "/", '-');
	g_autofree char *file = g_str_has_suffix(clean, iso ? ".iso" : ".img") ? g_strdup(clean) : g_strconcat(clean, iso ? ".iso" : ".img", NULL);
	n->out = g_build_filename(dir, file, NULL);
	g_autofree char *label = g_strdup(clean);
	char *dot = strrchr(label, '.');
	if (dot && (!strcmp(dot, ".iso") || !strcmp(dot, ".img")))
		*dot = 0;
	if (g_file_test(n->out, G_FILE_TEST_EXISTS)) {
		g_autofree char *msg = g_strdup_printf("“%s” is already in %s. Choose another name.", file, dir);
		gtk_widget_set_tooltip_text(n->name, msg);
		gtk_style_context_add_class(gtk_widget_get_style_context(n->name), "error");
		g_free(n->out);
		n->out = NULL;
		return;
	}
	g_autofree char *title = g_strdup_printf("Making “%s”…", file);
	sheet_progress(s, title);
	sheet_on_stop(s, stop, n);
	n->cancel = g_cancellable_new();
	if (n->folder) {
		sheet_log(s, "Making %s from the folder %s.", iso ? "a CD/DVD master (ISO 9660)" : "a Linux disk image (ext4)", n->src_dir);
		make_from_folder(n, iso, label);
		return;
	}
	const Item *it = model_find(n->key);
	if (!it) {
		ni_finish(n, FALSE, "The disk has gone: is it still plugged in?");
		return;
	}
	n->was_mounted = !it->is_disk && it->mount != NULL;
	if (it->mount || it->is_disk)
		sheet_log(s, "Unmounting “%s” while it's copied, so the image is whole.", it->name);
	sheet_set_progress(s, -1, "Unmounting");
	unmount_all(it, disk_unmounted, n);
}

static void on_cancel(Sheet *s, gpointer u)
{
	sheet_close(s);
	ni_free(u);
}

void new_image_start(const Item *it, gboolean folder)
{
	if (window_is_busy())
		return;
	NewImage *n = g_new0(NewImage, 1);
	n->folder = folder;
	n->in_fd = -1;
	if (folder) {
		n->src_dir = choose_file("Choose a Folder to Make an Image Of", GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, NULL);
		if (!n->src_dir) {
			ni_free(n);
			return;
		}
		n->src_name = g_path_get_basename(n->src_dir);
	} else {
		if (!it) {
			ni_free(n);
			return;
		}
		if (it->whole_fs)
			it = item_disk(it);
		const Item *d = item_disk(it);
		if (it->locked || (it->is_disk && d->system)) {
			show_error("An image of this can't be made.", "G4 Linux is running from this disk, so an image of it wouldn't be "
								   "whole. Start the Mac from the G4 Linux disc or stick to image it.");
			ni_free(n);
			return;
		}
		n->key = item_key(it);
		n->path = g_strdup(it->path);
		n->src_name = g_strdup(it->name);
		n->size = it->size;
		n->optical = d->optical;
	}
	g_autofree char *title = g_strdup_printf("New Image from “%s”", n->src_name);
	g_autofree char *size = n->size ? fmt_size(n->size) : NULL;
	g_autofree char *text = folder
		? g_strdup_printf("An image holding everything in the folder “%s”.", n->src_name)
		: g_strdup_printf("A copy of every byte of “%s” (%s), as %s. It's unmounted while it's copied.", n->src_name, size,
				  n->optical ? "a disc image (.iso), ready to burn" : "a disk image (.img), ready to restore");
	Sheet *s = folder ? sheet_new_glyph(GLYPH_NEW_IMAGE, title, text) : sheet_new(it, title, text);
	n->sheet = s;
	n->name = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(n->name), n->src_name);
	sheet_form_row(s, "Save as:", n->name);
	n->where = gtk_file_chooser_button_new("Where", GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER);
	g_autofree char *where = default_folder();
#ifdef TEST_HOOKS
	if (g_getenv("G4_DISKUTIL_TEST_SAVE")) {
		g_free(where);
		where = g_strdup(g_getenv("G4_DISKUTIL_TEST_SAVE"));
	}
#endif
	gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(n->where), where);
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(n->where), where);
	sheet_form_row(s, "Where:", n->where);
	if (folder) {
		n->format = gtk_combo_box_text_new();
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(n->format), "iso", "CD/DVD master (.iso)");
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(n->format), "img", "Linux disk image (.img, ext4)");
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(n->format), "iso");
		sheet_form_row(s, "Format:", n->format);
		sheet_note(s, "A CD/DVD master can be burned to a disc, and opened on a Mac or PC. A Linux disk image can be "
			      "opened in Disk Utility and changed.");
	}
	sheet_button(s, "Cancel", FALSE, on_cancel, n);
	sheet_button(s, "Save", TRUE, on_save, n);
	sheet_show(s);
	gtk_widget_grab_focus(n->name);
}

/* ---- Open Image ---- */

typedef struct {
	char *loop_path, *file;
	guint tries, id;
} Attach;

static void attach_free(Attach *a)
{
	g_free(a->loop_path);
	g_free(a->file);
	g_free(a);
}

/* Mount what's on the attached image (its own file system, or its partitions'). */
static gboolean mount_attached(gpointer u)
{
	Attach *a = u;
	UDisksClient *c = model_client();
	udisks_client_settle(c);
	GList *objs = g_dbus_object_manager_get_objects(udisks_client_get_object_manager(c));
	int found = 0;
	char *loop_dev = NULL;
	for (GList *l = objs; l; l = l->next) {
		UDisksObject *o = UDISKS_OBJECT(l->data);
		const char *path = g_dbus_object_get_object_path(G_DBUS_OBJECT(o));
		UDisksPartition *p = udisks_object_peek_partition(o);
		gboolean ours = !g_strcmp0(path, a->loop_path) || (p && !g_strcmp0(udisks_partition_get_table(p), a->loop_path));
		UDisksFilesystem *fs = udisks_object_peek_filesystem(o);
		if (!g_strcmp0(path, a->loop_path) && udisks_object_peek_block(o))
			loop_dev = g_strdup(udisks_block_get_device(udisks_object_peek_block(o)));
		if (ours && fs) {
			found++;
			const char *const *mp = udisks_filesystem_get_mount_points(fs);
			if (!mp || !mp[0])
				mount_volume_path(path, NULL, NULL);
		}
	}
	g_list_free_full(objs, g_object_unref);
	if (!found && ++a->tries < 25) {
		g_free(loop_dev);
		return G_SOURCE_CONTINUE;
	}
	model_refresh();
	if (loop_dev)
		window_select(loop_dev);
	g_free(loop_dev);
	a->id = 0;
	attach_free(a);
	return G_SOURCE_REMOVE;
}

static void on_attached(GObject *src, GAsyncResult *res, gpointer u)
{
	Attach *a = u;
	g_autoptr(GError) e = NULL;
	if (!udisks_manager_call_loop_setup_finish(UDISKS_MANAGER(src), &a->loop_path, NULL, res, &e)) {
		g_autofree char *why = udisks_error(e);
		if (why) {
			g_autofree char *base = g_path_get_basename(a->file);
			g_autofree char *t = g_strdup_printf("“%s” couldn't be opened.", base);
			show_error(t, why);
		}
		attach_free(a);
		return;
	}
	a->id = g_timeout_add(200, mount_attached, a);
}

void open_image_start(void)
{
	if (window_is_busy())
		return;
	g_autofree char *file = choose_file("Open a Disk Image", GTK_FILE_CHOOSER_ACTION_OPEN, NULL);
	if (!file)
		return;
	int fd = g_open(file, O_RDONLY | O_CLOEXEC, 0);
	if (fd < 0) {
		g_autofree char *base = g_path_get_basename(file);
		g_autofree char *t = g_strdup_printf("“%s” couldn't be opened.", base);
		show_error(t, g_strerror(errno));
		return;
	}
	GUnixFDList *fds = g_unix_fd_list_new_from_array(&fd, 1);
	GVariantBuilder ob;
	g_variant_builder_init(&ob, G_VARIANT_TYPE_VARDICT);
	/* Read-only: opening an image never changes it. */
	g_variant_builder_add(&ob, "{sv}", "read-only", g_variant_new_boolean(TRUE));
	Attach *a = g_new0(Attach, 1);
	a->file = g_strdup(file);
	UDisksManager *m = udisks_client_get_manager(model_client());
	set_proxy_timeout(m);
	udisks_manager_call_loop_setup(m, g_variant_new_handle(0), g_variant_builder_end(&ob), fds, NULL, on_attached, a);
	g_object_unref(fds);
}
