/* SPDX-License-Identifier: GPL-2.0-or-later */
/* partition.c: Partition. A simple editor for the volumes on a removable disk (a USB
 * stick, a card, an external disk) or a disk image: its map drawn across the sheet, each
 * volume in proportion; click one to resize or delete it, or free space to add a volume
 * there. Each change is made when its button is clicked, after a plain question for
 * anything that loses data, and all of it through udisks (so polkit asks):
 * CreatePartitionAndFormat, Partition.Delete, and Filesystem and Partition.Resize where
 * the file system can be resized (udisks says which). Master Boot Record and GUID maps
 * only: udisks can't change an Apple Partition Map (erase the disk with a new map). */
#include "diskutil.h"
#include <string.h>

#define MB (1000ULL * 1000ULL)
#define MiB (1024ULL * 1024ULL)

/* libblockdev's resize modes, as udisks's CanResize reports them */
enum { OFFLINE_SHRINK = 1 << 1, OFFLINE_GROW = 1 << 2, ONLINE_SHRINK = 1 << 3, ONLINE_GROW = 1 << 4 };

typedef struct {
	gboolean free;
	guint64 start, size;
	char *key, *path, *device, *name, *fstype, *fsversion;
	gboolean mounted;
	guint64 used;
	gboolean have_used;
	guint32 colour;
	double x0, x1;   /* where it's drawn */
} Slot;

typedef struct {
	const char *id, *name, *udisks, *dos_type, *gpt_type;
} Kind;

static const Kind kinds[] = {
	{"fat32", "MS-DOS (FAT32)", "vfat", "0x0c", "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"},
	{"exfat", "ExFAT", "exfat", "0x07", "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"},
	{"ext4", "Linux (ext4)", "ext4", "0x83", "0fc63daf-8483-4772-8e79-3d69d8477de4"},
};

typedef struct {
	Sheet *sheet;
	char *disk_key, *disk_path, *disk_name, *table;
	guint64 disk_size;
	GPtrArray *slots;
	int sel;
	GtkWidget *map, *add_btn, *del_btn, *form, *status_row, *spinner, *status, *expander, *log_view, *done_btn;
	GtkTextBuffer *log;
	gboolean busy;
	int volumes;
	/* The form */
	GtkWidget *name, *format, *size, *scheme, *act;
	double unit;
	guint64 resize_mode;
	gboolean resize_known;
	guint64 grow_room;
	/* The change being made */
	char *op_path, *op_name, *op_fstype;
	guint64 op_size, op_old;
	gboolean op_was_mounted;
	guint refresh_id, resize_q;
	guint64 want_size;     /* what was chosen, kept while Disk Utility asks */
	char *want_scheme;
} Part;

static void build_form(Part *p);
static void rebuild(Part *p);

static void slot_free(gpointer x)
{
	Slot *s = x;
	g_free(s->key);
	g_free(s->path);
	g_free(s->device);
	g_free(s->name);
	g_free(s->fstype);
	g_free(s->fsversion);
	g_free(s);
}

gboolean partition_possible(const Item *it, const char **why)
{
	*why = NULL;
	if (!it)
		return FALSE;
	const Item *d = item_disk(it);
	if (d->locked || d->system) {
		*why = d->locked;
		return FALSE;
	}
	if (d->optical) {
		*why = "Discs can't be partitioned.";
		return FALSE;
	}
	if (!(d->media == MEDIA_STICK || d->media == MEDIA_CARD || d->media == MEDIA_EXTERNAL || d->media == MEDIA_IMAGE || d->test)) {
		*why = "Disk Utility partitions removable disks only: USB sticks, cards, external disks and disk images.";
		return FALSE;
	}
	if (d->read_only) {
		*why = d->loop ? "This disk image was opened read-only." : "This disk is locked (read-only).";
		return FALSE;
	}
	if (!d->has_media) {
		*why = "There's no disk in it.";
		return FALSE;
	}
	if (d->table && strcmp(d->table, "dos") && strcmp(d->table, "gpt")) {
		*why = d->table && !strcmp(d->table, "mac")
			   ? "Disk Utility can't change an Apple Partition Map. To divide this disk, erase it with a Master Boot "
			     "Record or GUID Partition Map first."
			   : "Disk Utility can't change this kind of partition map.";
		return FALSE;
	}
	return TRUE;
}

/* ---- The map ---- */

static void slots_build(Part *p)
{
	if (p->slots)
		g_ptr_array_free(p->slots, TRUE);
	p->slots = g_ptr_array_new_with_free_func(slot_free);
	p->volumes = 0;
	const Item *d = model_find(p->disk_key);
	if (!d)
		return;
	g_free(p->table);
	p->table = g_strdup(d->table);
	p->disk_size = d->size;
	if (!d->table)
		return;
	guint64 cursor = MiB, end = d->size - (!strcmp(d->table, "gpt") ? MiB : 0);
	for (guint i = 0; i < d->kids->len; i++) {
		const Item *v = d->kids->pdata[i];
		if (v->hidden || v->whole_fs)
			continue;
		if (v->offset > cursor + MiB) {
			Slot *f = g_new0(Slot, 1);
			f->free = TRUE;
			f->start = (cursor + MiB - 1) / MiB * MiB;
			f->size = (v->offset - f->start) / MiB * MiB;
			f->colour = 0xffffff;
			if (f->size >= MiB)
				g_ptr_array_add(p->slots, f);
			else
				slot_free(f);
		}
		Slot *s = g_new0(Slot, 1);
		s->start = v->offset;
		s->size = v->size;
		s->key = item_key(v);
		s->path = g_strdup(v->path);
		s->device = g_strdup(v->device);
		s->name = g_strdup(v->name);
		s->fstype = g_strdup(v->fstype);
		s->fsversion = g_strdup(v->fsversion);
		s->mounted = v->mount != NULL;
		s->colour = fs_colour(v);
		g_ptr_array_add(p->slots, s);
		p->volumes++;
		cursor = MAX(cursor, v->offset + v->size);
	}
	if (end > cursor + MiB) {
		Slot *f = g_new0(Slot, 1);
		f->free = TRUE;
		f->start = (cursor + MiB - 1) / MiB * MiB;
		f->size = (end - f->start) / MiB * MiB;
		f->colour = 0xffffff;
		g_ptr_array_add(p->slots, f);
	}
}

static gboolean map_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	Part *p = u;
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w) - 4, minw = 26, gap = 3;
	guint n = p->slots ? p->slots->len : 0;
	if (!n) {
		rounded(cr, 1.5, 1.5, W - 3, H, 6);
		set_rgb(cr, 0xffffff, 1);
		cairo_fill_preserve(cr);
		set_rgb(cr, 0xb9b9be, 1);
		cairo_stroke(cr);
		text_at(w, cr, p->table ? "No volumes" : "No partition map", W / 2, H / 2 - 8, 13, 500, 0x86868b, .5, 0);
		return FALSE;
	}
	/* Each in proportion, the smallest still wide enough to click */
	double room = W - gap * (n - 1), big = 0;
	for (guint i = 0; i < n; i++) {
		Slot *s = p->slots->pdata[i];
		if (room * s->size / p->disk_size >= minw)
			big += s->size;
		else
			room -= minw;
	}
	double x = 0;
	for (guint i = 0; i < n; i++) {
		Slot *s = p->slots->pdata[i];
		double sw = room * s->size / p->disk_size >= minw && big > 0 ? room * s->size / big : minw;
		if (i == n - 1)
			sw = W - x;
		s->x0 = x;
		s->x1 = x + sw;
		rounded(cr, x + 1.5, 1.5, sw - 3, H, 6);
		set_rgb(cr, s->colour, 1);
		cairo_fill_preserve(cr);
		if (s->free) {
			double dash[] = {4, 3};
			cairo_set_dash(cr, dash, 2, 0);
		}
		set_rgb(cr, s->free ? 0xa9a9ae : 0x000000, s->free ? 1 : .15);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		cairo_set_dash(cr, NULL, 0, 0);
		if ((int)i == p->sel) {
			/* The chosen one: a dark ring, seen on any colour */
			rounded(cr, x + 1.5, 1.5, sw - 3, H, 6);
			set_rgb(cr, 0x1d1d1f, .85);
			cairo_set_line_width(cr, 3);
			cairo_stroke(cr);
			rounded(cr, x + 3.5, 3.5, sw - 7, H - 4, 4.5);
			set_rgb(cr, 0xffffff, .9);
			cairo_set_line_width(cr, 1.2);
			cairo_stroke(cr);
		}
		guint32 tc = s->free || s->colour == 0xffcc00 ? 0x1d1d1f : 0xffffff;
		g_autofree char *size = fmt_size(s->size);
		if (sw > 64) {
			text_at(w, cr, s->free ? "Free space" : s->name, x + 10, H / 2 - 16, 13, 600, tc, 0, sw - 18);
			text_at(w, cr, size, x + 10, H / 2 + 1, 12, 400, tc, 0, sw - 18);
		}
		x += sw + gap;
	}
	return FALSE;
}

static gboolean map_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w;
	Part *p = u;
	if (p->busy || !p->slots)
		return FALSE;
	for (guint i = 0; i < p->slots->len; i++) {
		Slot *s = p->slots->pdata[i];
		if (e->x >= s->x0 && e->x < s->x1) {
			p->sel = (int)i;
			build_form(p);
			gtk_widget_queue_draw(p->map);
			return TRUE;
		}
	}
	return FALSE;
}

/* ---- Saying what's happening ---- */

static void say(Part *p, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void say(Part *p, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	g_autofree char *line = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(p->log, &end);
	if (gtk_text_buffer_get_char_count(p->log))
		gtk_text_buffer_insert(p->log, &end, "\n", 1);
	gtk_text_buffer_insert(p->log, &end, line, -1);
}

static void set_busy(Part *p, gboolean busy, const char *status)
{
	p->busy = busy;
	gtk_widget_set_visible(p->spinner, busy);
	if (busy)
		gtk_spinner_start(GTK_SPINNER(p->spinner));
	else
		gtk_spinner_stop(GTK_SPINNER(p->spinner));
	gtk_label_set_text(GTK_LABEL(p->status), status ? status : "");
	GtkStyleContext *sc = gtk_widget_get_style_context(p->status);
	gtk_style_context_remove_class(sc, "du-error");
	gtk_widget_set_sensitive(p->form, !busy);
	gtk_widget_set_sensitive(p->add_btn, !busy);
	gtk_widget_set_sensitive(p->del_btn, !busy);
	gtk_widget_set_sensitive(p->done_btn, !busy);
}

static gboolean do_rebuild(gpointer u)
{
	Part *p = u;
	p->refresh_id = 0;
	rebuild(p);
	return G_SOURCE_REMOVE;
}

/* A change is done: say so, and redraw the map once udisks has caught up. */
static void op_done(Part *p, gboolean ok, const char *why, const char *what)
{
	set_busy(p, FALSE, NULL);
	if (ok) {
		say(p, "%s", what);
		gtk_label_set_text(GTK_LABEL(p->status), what);
	} else if (why) {
		say(p, "It couldn't be done: %s", why);
		gtk_label_set_text(GTK_LABEL(p->status), why);
		gtk_style_context_add_class(gtk_widget_get_style_context(p->status), "du-error");
		gtk_expander_set_expanded(GTK_EXPANDER(p->expander), TRUE);
	} else
		gtk_label_set_text(GTK_LABEL(p->status), "Nothing was changed.");
	model_refresh();
	if (p->refresh_id)
		g_source_remove(p->refresh_id);
	p->refresh_id = g_timeout_add(700, do_rebuild, p);
}

/* ---- Delete ---- */

static void on_deleted(GObject *src, GAsyncResult *res, gpointer u)
{
	Part *p = u;
	g_autoptr(GError) e = NULL;
	gboolean ok = udisks_partition_call_delete_finish(UDISKS_PARTITION(src), res, &e);
	g_autofree char *why = ok ? NULL : udisks_error(e);
	g_autofree char *what = g_strdup_printf("Deleted “%s”.", p->op_name);
	p->sel = -1;
	op_done(p, ok, why, what);
}

static void delete_unmounted(gboolean ok, const char *why, gpointer u)
{
	Part *p = u;
	if (!ok) {
		op_done(p, FALSE, why, NULL);
		return;
	}
	UDisksObject *o = udisks_client_peek_object(model_client(), p->op_path);
	UDisksPartition *pt = o ? udisks_object_peek_partition(o) : NULL;
	if (!pt) {
		op_done(p, FALSE, "The volume has gone.", NULL);
		return;
	}
	set_proxy_timeout(pt);
	udisks_partition_call_delete(pt, no_options(), NULL, on_deleted, p);
}

static void on_delete_confirmed(GtkButton *b, gpointer u)
{
	(void)b;
	Part *p = u;
	Slot *s = p->slots->pdata[p->sel];
	g_free(p->op_path);
	g_free(p->op_name);
	p->op_path = g_strdup(s->path);
	p->op_name = g_strdup(s->name);
	g_autofree char *st = g_strdup_printf("Deleting “%s”…", s->name);
	say(p, "Deleting the volume “%s” (%s).", s->name, s->device);
	set_busy(p, TRUE, st);
	const Item *v = model_find(s->key);
	if (!v) {
		op_done(p, FALSE, "The volume has gone.", NULL);
		return;
	}
	unmount_all(v, delete_unmounted, p);
}

/* ---- Add ---- */

static void on_created(GObject *src, GAsyncResult *res, gpointer u)
{
	Part *p = u;
	g_autoptr(GError) e = NULL;
	g_autofree char *created = NULL;
	gboolean ok = udisks_partition_table_call_create_partition_and_format_finish(UDISKS_PARTITION_TABLE(src), &created, res, &e);
	g_autofree char *why = ok ? NULL : udisks_error(e);
	g_autofree char *what = g_strdup_printf("Added “%s”.", p->op_name);
	if (ok)
		mount_volume_path(created, NULL, NULL);
	p->sel = -1;
	op_done(p, ok, why, what);
}

static void on_add(GtkButton *b, gpointer u)
{
	(void)b;
	Part *p = u;
	Slot *s = p->slots->pdata[p->sel];
	const char *kid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(p->format));
	const Kind *k = &kinds[0];
	for (guint i = 0; i < G_N_ELEMENTS(kinds); i++)
		if (!g_strcmp0(kid, kinds[i].id))
			k = &kinds[i];
	g_free(p->op_name);
	p->op_name = volume_name_for(k->id, gtk_entry_get_text(GTK_ENTRY(p->name)));
	guint64 size = (guint64)(gtk_spin_button_get_value(GTK_SPIN_BUTTON(p->size)) * p->unit);
	size = size / MiB * MiB;
	if (size >= s->size - MiB)
		size = s->size;
	UDisksObject *o = udisks_client_peek_object(model_client(), p->disk_path);
	UDisksPartitionTable *t = o ? udisks_object_peek_partition_table(o) : NULL;
	if (!t) {
		op_done(p, FALSE, "The disk's partition map has gone.", NULL);
		return;
	}
	g_autofree char *sz = fmt_size(size);
	g_autofree char *st = g_strdup_printf("Adding “%s”…", p->op_name);
	say(p, "Adding a volume “%s” (%s, %s).", p->op_name, sz, k->name);
	set_busy(p, TRUE, st);
	GVariantBuilder fo;
	g_variant_builder_init(&fo, G_VARIANT_TYPE_VARDICT);
	g_variant_builder_add(&fo, "{sv}", "label", g_variant_new_string(p->op_name));
	if (!strcmp(k->id, "ext4"))
		g_variant_builder_add(&fo, "{sv}", "take-ownership", g_variant_new_boolean(TRUE));
	if (!strcmp(k->id, "fat32") && size >= 256 * MiB) {
		const char *args[] = {"-F", "32", NULL};
		g_variant_builder_add(&fo, "{sv}", "mkfs-args", g_variant_new_strv(args, -1));
	}
	gboolean gpt = !g_strcmp0(p->table, "gpt");
	set_proxy_timeout(t);
	udisks_partition_table_call_create_partition_and_format(t, s->start, size, gpt ? k->gpt_type : k->dos_type, gpt ? p->op_name : "",
								 no_options(), k->udisks, g_variant_builder_end(&fo), NULL,
								 on_created, p);
}

/* ---- Resize ---- */

static void resize_remount(Part *p, gboolean ok, const char *why)
{
	g_autofree char *a = fmt_size(p->op_old), *b = fmt_size(p->op_size);
	g_autofree char *what = g_strdup_printf("Resized “%s” from %s to %s.", p->op_name, a, b);
	if (p->op_was_mounted)
		mount_volume_path(p->op_path, NULL, NULL);
	op_done(p, ok, why, what);
}

static void on_fs_resized(GObject *src, GAsyncResult *res, gpointer u);

static void on_part_resized(GObject *src, GAsyncResult *res, gpointer u)
{
	Part *p = u;
	g_autoptr(GError) e = NULL;
	if (!udisks_partition_call_resize_finish(UDISKS_PARTITION(src), res, &e)) {
		g_autofree char *why = udisks_error(e);
		resize_remount(p, FALSE, why);
		return;
	}
	if (p->op_size > p->op_old) {
		/* Grown: now the file system, to fill it */
		say(p, "Growing the file system to fill the volume.");
		UDisksObject *o = udisks_client_peek_object(model_client(), p->op_path);
		UDisksFilesystem *fs = o ? udisks_object_peek_filesystem(o) : NULL;
		if (!fs) {
			resize_remount(p, FALSE, "The volume's file system has gone.");
			return;
		}
		set_proxy_timeout(fs);
		udisks_filesystem_call_resize(fs, 0, no_options(), NULL, on_fs_resized, p);
		return;
	}
	resize_remount(p, TRUE, NULL);
}

static void on_fs_resized(GObject *src, GAsyncResult *res, gpointer u)
{
	Part *p = u;
	g_autoptr(GError) e = NULL;
	if (!udisks_filesystem_call_resize_finish(UDISKS_FILESYSTEM(src), res, &e)) {
		g_autofree char *why = udisks_error(e);
		resize_remount(p, FALSE, why);
		return;
	}
	if (p->op_size < p->op_old) {
		/* Shrunk: now the partition, to match */
		say(p, "Shrinking the partition to match.");
		UDisksObject *o = udisks_client_peek_object(model_client(), p->op_path);
		UDisksPartition *pt = o ? udisks_object_peek_partition(o) : NULL;
		if (!pt) {
			resize_remount(p, FALSE, "The volume has gone.");
			return;
		}
		set_proxy_timeout(pt);
		udisks_partition_call_resize(pt, p->op_size, no_options(), NULL, on_part_resized, p);
		return;
	}
	resize_remount(p, TRUE, NULL);
}

static void resize_unmounted(gboolean ok, const char *why, gpointer u)
{
	Part *p = u;
	if (!ok) {
		op_done(p, FALSE, why, NULL);
		return;
	}
	UDisksObject *o = udisks_client_peek_object(model_client(), p->op_path);
	if (p->op_size < p->op_old) {
		say(p, "Shrinking the file system first.");
		UDisksFilesystem *fs = o ? udisks_object_peek_filesystem(o) : NULL;
		if (!fs) {
			op_done(p, FALSE, "The volume's file system has gone.", NULL);
			return;
		}
		set_proxy_timeout(fs);
		udisks_filesystem_call_resize(fs, p->op_size, no_options(), NULL, on_fs_resized, p);
	} else {
		say(p, "Growing the partition first.");
		UDisksPartition *pt = o ? udisks_object_peek_partition(o) : NULL;
		if (!pt) {
			op_done(p, FALSE, "The volume has gone.", NULL);
			return;
		}
		set_proxy_timeout(pt);
		udisks_partition_call_resize(pt, p->op_size, no_options(), NULL, on_part_resized, p);
	}
}

static void on_resize_confirmed(GtkButton *b, gpointer u)
{
	(void)b;
	Part *p = u;
	Slot *s = p->slots->pdata[p->sel];
	g_free(p->op_path);
	g_free(p->op_name);
	p->op_path = g_strdup(s->path);
	p->op_name = g_strdup(s->name);
	p->op_old = s->size;
	p->op_size = p->want_size;
	p->op_was_mounted = s->mounted;
	g_autofree char *st = g_strdup_printf("Resizing “%s”…", s->name);
	say(p, "Resizing the volume “%s” (%s).", s->name, s->device);
	set_busy(p, TRUE, st);
	const Item *v = model_find(s->key);
	if (!v) {
		op_done(p, FALSE, "The volume has gone.", NULL);
		return;
	}
	unmount_all(v, resize_unmounted, p);
}

/* ---- Making a partition map, on a disk that has none ---- */

static void on_map_made(GObject *src, GAsyncResult *res, gpointer u)
{
	Part *p = u;
	g_autoptr(GError) e = NULL;
	gboolean ok = udisks_block_call_format_finish(UDISKS_BLOCK(src), res, &e);
	g_autofree char *why = ok ? NULL : udisks_error(e);
	op_done(p, ok, why, "Wrote a new partition map. Click the free space to add a volume.");
}

static void map_unmounted(gboolean ok, const char *why, gpointer u)
{
	Part *p = u;
	if (!ok) {
		op_done(p, FALSE, why, NULL);
		return;
	}
	UDisksObject *o = udisks_client_peek_object(model_client(), p->disk_path);
	UDisksBlock *b = o ? udisks_object_peek_block(o) : NULL;
	if (!b) {
		op_done(p, FALSE, "The disk has gone.", NULL);
		return;
	}
	set_proxy_timeout(b);
	udisks_block_call_format(b, p->op_fstype, no_options(), NULL, on_map_made, p);
}

static void on_map_confirmed(GtkButton *b, gpointer u)
{
	(void)b;
	Part *p = u;
	g_free(p->op_fstype);
	p->op_fstype = g_strdup(p->want_scheme ? p->want_scheme : "dos");
	say(p, "Writing a new %s on “%s”.", table_name(p->op_fstype), p->disk_name);
	set_busy(p, TRUE, "Writing a partition map…");
	const Item *d = model_find(p->disk_key);
	if (!d) {
		op_done(p, FALSE, "The disk has gone.", NULL);
		return;
	}
	unmount_all(d, map_unmounted, p);
}

/* ---- The form under the map: for the chosen volume or free space ---- */

static void clear_form(Part *p)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(p->form));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	p->name = p->format = p->size = p->scheme = p->act = NULL;
}

static GtkWidget *row(Part *p, int r, const char *caption, GtkWidget *field)
{
	GtkWidget *l = gtk_label_new(caption);
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	gtk_widget_set_size_request(l, 70, -1);
	gtk_grid_attach(GTK_GRID(p->form), l, 0, r, 1, 1);
	gtk_widget_set_hexpand(field, TRUE);
	gtk_grid_attach(GTK_GRID(p->form), field, 1, r, 1, 1);
	return field;
}

static GtkWidget *note(const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 56);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "du-sheet-note");
	return l;
}

static GtkWidget *size_spin(Part *p, guint64 min, guint64 max, guint64 value)
{
	p->unit = p->disk_size < 4000 * MB ? (double)MB : 1000.0 * MB;
	int digits = p->unit == (double)MB ? 0 : 2;
	double step = p->unit == (double)MB ? 1 : 0.1;
	GtkWidget *sp = gtk_spin_button_new_with_range(min / p->unit, max / p->unit, step);
	gtk_spin_button_set_digits(GTK_SPIN_BUTTON(sp), digits);
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(sp), value / p->unit);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_box_pack_start(GTK_BOX(box), sp, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_label_new(p->unit == (double)MB ? "MB" : "GB"), FALSE, FALSE, 0);
	g_autofree char *lo = fmt_size(min), *hi = fmt_size(max);
	g_autofree char *range = g_strdup_printf("(%s to %s)", lo, hi);
	GtkWidget *r = gtk_label_new(range);
	gtk_style_context_add_class(gtk_widget_get_style_context(r), "du-sheet-note");
	gtk_box_pack_start(GTK_BOX(box), r, FALSE, FALSE, 0);
	p->size = sp;
	return box;
}

static void on_ask(GtkButton *b, gpointer u);

static void on_can_resize(GObject *src, GAsyncResult *res, gpointer u)
{
	Part *p = u;
	p->resize_q = 0;
	g_autoptr(GVariant) v = NULL;
	g_autoptr(GError) e = NULL;
	gboolean avail = FALSE;
	guint64 mode = 0;
	if (udisks_manager_call_can_resize_finish(UDISKS_MANAGER(src), &v, res, &e) && v) {
		const char *util;
		g_variant_get(v, "(bt&s)", &avail, &mode, &util);
	}
	p->resize_known = TRUE;
	p->resize_mode = avail ? mode : 0;
	if (p->sel >= 0)
		build_form(p);
}

static void build_form(Part *p)
{
	clear_form(p);
	gtk_widget_set_sensitive(p->del_btn, p->sel >= 0 && p->slots && !((Slot *)p->slots->pdata[p->sel])->free);
	gboolean any_free = FALSE;
	for (guint i = 0; p->slots && i < p->slots->len; i++)
		any_free |= ((Slot *)p->slots->pdata[i])->free;
	gboolean full_mbr = !g_strcmp0(p->table, "dos") && p->volumes >= 4;
	gtk_widget_set_sensitive(p->add_btn, any_free && !full_mbr && p->table);
	gtk_widget_set_tooltip_text(p->add_btn, full_mbr ? "A Master Boot Record holds four volumes at most." : any_free ? "Add a volume in free space"
												      : "There's no free space: shrink a volume first.");
	int r = 0;
	if (!p->table) {
		gtk_grid_attach(GTK_GRID(p->form), note("This disk has no partition map. Writing one erases anything on the disk; "
							"then you can add volumes to it."), 0, r++, 2, 1);
		p->scheme = gtk_combo_box_text_new();
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->scheme), "dos", "Master Boot Record");
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->scheme), "gpt", "GUID Partition Map");
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->scheme), "dos");
		row(p, r++, "Scheme:", p->scheme);
		p->act = gtk_button_new_with_label("Write Partition Map…");
		g_object_set_data(G_OBJECT(p->act), "ask", (gpointer) "map");
	} else if (p->sel < 0) {
		gtk_grid_attach(GTK_GRID(p->form), note("Click a volume in the map to resize or delete it, or free space to add a "
							"volume there."), 0, r++, 2, 1);
	} else {
		Slot *s = p->slots->pdata[p->sel];
		if (s->free) {
			p->name = gtk_entry_new();
			gtk_entry_set_text(GTK_ENTRY(p->name), "Untitled");
			row(p, r++, "Name:", p->name);
			p->format = gtk_combo_box_text_new();
			for (guint i = 0; i < G_N_ELEMENTS(kinds); i++)
				if (strcmp(kinds[i].id, "exfat") || have_tool("mkfs.exfat"))
					gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->format), kinds[i].id, kinds[i].name);
			gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->format), "fat32");
			row(p, r++, "Format:", p->format);
			row(p, r++, "Size:", size_spin(p, MIN(16 * MiB, s->size), s->size, s->size));
			p->act = gtk_button_new_with_label("Add Volume");
			gtk_style_context_add_class(gtk_widget_get_style_context(p->act), "suggested-action");
			g_signal_connect(p->act, "clicked", G_CALLBACK(on_add), p);
			gtk_widget_set_sensitive(p->act, !full_mbr);
			if (full_mbr)
				gtk_grid_attach(GTK_GRID(p->form), note("A Master Boot Record holds four volumes at most."), 0, r++, 2, 1);
		} else {
			GtkWidget *nl = gtk_label_new(s->name);
			gtk_label_set_xalign(GTK_LABEL(nl), 0);
			row(p, r++, "Name:", nl);
			GtkWidget *fl = gtk_label_new(fs_name(s->fstype, s->fsversion));
			gtk_label_set_xalign(GTK_LABEL(fl), 0);
			row(p, r++, "Format:", fl);
			/* How far it could grow: into the free space just after it */
			p->grow_room = 0;
			if ((guint)p->sel + 1 < p->slots->len && ((Slot *)p->slots->pdata[p->sel + 1])->free)
				p->grow_room = ((Slot *)p->slots->pdata[p->sel + 1])->size;
			const Item *v = model_find(s->key);
			guint64 used = 0;
			if (v && v->mount) {
				used = v->size > v->avail ? v->size - v->avail : 0;
			}
			gboolean shrink = (p->resize_mode & (OFFLINE_SHRINK | ONLINE_SHRINK)) != 0;
			gboolean grow = (p->resize_mode & (OFFLINE_GROW | ONLINE_GROW)) != 0 && p->grow_room > 0;
			guint64 min = shrink ? MAX(used + used / 10, 32 * MiB) : s->size, max = grow ? s->size + p->grow_room : s->size;
			if (min > s->size)
				min = s->size;
			row(p, r++, "Size:", size_spin(p, min, max, s->size));
			gtk_widget_set_sensitive(p->size, shrink || grow);
			p->act = gtk_button_new_with_label("Resize…");
			g_object_set_data(G_OBJECT(p->act), "ask", (gpointer) "resize");
			const char *why = !s->fstype ? "There's no file system to resize."
					: !p->resize_known ? "Checking whether it can be resized…"
					: !shrink && !grow ? (p->resize_mode ? "There's no free space after it to grow into."
									     : "This kind of volume can't be resized.")
							   : NULL;
			if (why)
				gtk_grid_attach(GTK_GRID(p->form), note(why), 0, r++, 2, 1);
			gtk_widget_set_sensitive(p->act, why == NULL);
			if (!p->resize_known && s->fstype && !p->resize_q) {
				p->resize_q = 1;
				UDisksManager *m = udisks_client_get_manager(model_client());
				udisks_manager_call_can_resize(m, s->fstype, NULL, on_can_resize, p);
			}
		}
	}
	if (p->act) {
		if (g_object_get_data(G_OBJECT(p->act), "ask"))
			g_signal_connect(p->act, "clicked", G_CALLBACK(on_ask), p);
		gtk_widget_set_halign(p->act, GTK_ALIGN_END);
		gtk_grid_attach(GTK_GRID(p->form), p->act, 1, r++, 1, 1);
	}
	gtk_widget_show_all(p->form);
}

/* Changes that lose data, or could, ask first: in the form, in plain words. */
static void on_ask_cancel(GtkButton *b, gpointer u)
{
	(void)b;
	build_form(u);
}

static void ask(Part *p, const char *question, const char *button, GCallback yes)
{
	/* Keep what was chosen (the size, the scheme) while asking */
	if (p->size)
		p->want_size = (guint64)(gtk_spin_button_get_value(GTK_SPIN_BUTTON(p->size)) * p->unit) / MiB * MiB;
	g_free(p->want_scheme);
	p->want_scheme = p->scheme ? g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(p->scheme))) : NULL;
	clear_form(p);
	GtkWidget *q = note(question);
	gtk_style_context_remove_class(gtk_widget_get_style_context(q), "du-sheet-note");
	gtk_style_context_add_class(gtk_widget_get_style_context(q), "du-sheet-text");
	gtk_grid_attach(GTK_GRID(p->form), q, 0, 0, 2, 1);
	GtkWidget *btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_widget_set_halign(btns, GTK_ALIGN_END);
	GtkWidget *no = gtk_button_new_with_label("Cancel"), *yesb = gtk_button_new_with_label(button);
	gtk_style_context_add_class(gtk_widget_get_style_context(yesb), "suggested-action");
	gtk_box_pack_start(GTK_BOX(btns), no, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(btns), yesb, FALSE, FALSE, 0);
	gtk_grid_attach(GTK_GRID(p->form), btns, 0, 1, 2, 1);
	g_signal_connect(no, "clicked", G_CALLBACK(on_ask_cancel), p);
	g_signal_connect(yesb, "clicked", yes, p);
	gtk_widget_show_all(p->form);
	gtk_widget_grab_focus(no);
}

static void on_ask(GtkButton *b, gpointer u)
{
	Part *p = u;
	const char *what = g_object_get_data(G_OBJECT(b), "ask");
	g_autofree char *size = fmt_size(p->disk_size);
	if (!strcmp(what, "map")) {
		const char *sid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(p->scheme));
		g_autofree char *q = g_strdup_printf("Write a new %s on “%s” (%s)? Everything on the disk will be erased, and "
						     "can't be got back.", table_name(sid), p->disk_name, size);
		ask(p, q, "Erase and Write", G_CALLBACK(on_map_confirmed));
	} else if (!strcmp(what, "resize")) {
		Slot *s = p->slots->pdata[p->sel];
		guint64 to = (guint64)(gtk_spin_button_get_value(GTK_SPIN_BUTTON(p->size)) * p->unit);
		g_autofree char *now = fmt_size(s->size), *want = fmt_size(to);
		g_autofree char *q = g_strdup_printf("Resize “%s” from %s to %s? Its files are kept, but copy anything important "
						     "somewhere else first: a volume interrupted while it's being resized can be lost. "
						     "It's unmounted while it's resized.", s->name, now, want);
		ask(p, q, "Resize", G_CALLBACK(on_resize_confirmed));
	}
}

static void on_minus(GtkButton *b, gpointer u)
{
	(void)b;
	Part *p = u;
	if (p->sel < 0 || ((Slot *)p->slots->pdata[p->sel])->free)
		return;
	Slot *s = p->slots->pdata[p->sel];
	g_autofree char *size = fmt_size(s->size);
	g_autofree char *q = g_strdup_printf("Delete the volume “%s” (%s)? Everything on it will be erased, and can't be got "
					     "back. The disk's other volumes are left as they are.", s->name, size);
	ask(p, q, "Delete", G_CALLBACK(on_delete_confirmed));
}

static void on_plus(GtkButton *b, gpointer u)
{
	(void)b;
	Part *p = u;
	/* The chosen free space, or the biggest */
	if (p->sel < 0 || !((Slot *)p->slots->pdata[p->sel])->free) {
		guint64 best = 0;
		for (guint i = 0; i < p->slots->len; i++) {
			Slot *s = p->slots->pdata[i];
			if (s->free && s->size > best) {
				best = s->size;
				p->sel = (int)i;
			}
		}
	}
	build_form(p);
	gtk_widget_queue_draw(p->map);
}

static void rebuild(Part *p)
{
	int keep = p->sel;
	guint64 keep_start = keep >= 0 && p->slots && (guint)keep < p->slots->len ? ((Slot *)p->slots->pdata[keep])->start : 0;
	slots_build(p);
	p->sel = -1;
	for (guint i = 0; keep >= 0 && i < p->slots->len; i++)
		if (((Slot *)p->slots->pdata[i])->start == keep_start)
			p->sel = (int)i;
	p->resize_known = FALSE;
	p->resize_mode = 0;
	build_form(p);
	gtk_widget_queue_draw(p->map);
}

static void on_done(Sheet *s, gpointer u)
{
	Part *p = u;
	if (p->busy)
		return;
	if (p->refresh_id)
		g_source_remove(p->refresh_id);
	sheet_close(s);
	if (p->slots)
		g_ptr_array_free(p->slots, TRUE);
	g_free(p->disk_key);
	g_free(p->disk_path);
	g_free(p->disk_name);
	g_free(p->table);
	g_free(p->op_path);
	g_free(p->op_name);
	g_free(p->op_fstype);
	g_free(p->want_scheme);
	g_free(p);
}

void partition_start(const Item *it)
{
	const char *why;
	if (!partition_possible(it, &why) || window_is_busy())
		return;
	const Item *d = item_disk(it);
	Part *p = g_new0(Part, 1);
	p->sel = -1;
	p->disk_key = item_key(d);
	p->disk_path = g_strdup(d->path);
	p->disk_name = g_strdup(d->name);
	g_autofree char *title = g_strdup_printf("Partition “%s”", d->name);
	g_autofree char *size = fmt_size(d->size);
	g_autofree char *text = g_strdup_printf("Add, resize or delete the volumes on this %s disk (%s). Each change is made "
						"when you click its button; Disk Utility asks first before anything is erased.",
						table_name(d->table), size);
	Sheet *s = sheet_new(it, title, text);
	p->sheet = s;
	GtkWidget *body = sheet_body(s);
	p->map = gtk_drawing_area_new();
	gtk_widget_set_size_request(p->map, 440, 60);
	gtk_widget_add_events(p->map, GDK_BUTTON_PRESS_MASK);
	g_signal_connect(p->map, "draw", G_CALLBACK(map_draw), p);
	g_signal_connect(p->map, "button-press-event", G_CALLBACK(map_press), p);
	gtk_box_pack_start(GTK_BOX(body), p->map, FALSE, FALSE, 4);
	GtkWidget *pm = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(pm), "linked");
	p->add_btn = gtk_button_new_with_label("+");
	p->del_btn = gtk_button_new_with_label("−");
	gtk_widget_set_tooltip_text(p->del_btn, "Delete the chosen volume");
	g_signal_connect(p->add_btn, "clicked", G_CALLBACK(on_plus), p);
	g_signal_connect(p->del_btn, "clicked", G_CALLBACK(on_minus), p);
	gtk_box_pack_start(GTK_BOX(pm), p->add_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pm), p->del_btn, FALSE, FALSE, 0);
	gtk_widget_set_halign(pm, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(body), pm, FALSE, FALSE, 0);
	p->form = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(p->form), 8);
	gtk_grid_set_column_spacing(GTK_GRID(p->form), 10);
	gtk_widget_set_margin_top(p->form, 6);
	gtk_box_pack_start(GTK_BOX(body), p->form, FALSE, FALSE, 0);
	p->status_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	p->spinner = gtk_spinner_new();
	gtk_widget_set_no_show_all(p->spinner, TRUE);
	gtk_box_pack_start(GTK_BOX(p->status_row), p->spinner, FALSE, FALSE, 0);
	p->status = note("");
	gtk_box_pack_start(GTK_BOX(p->status_row), p->status, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(body), p->status_row, FALSE, FALSE, 0);
	p->expander = gtk_expander_new("Show Details");
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(sw), "du-log");
	gtk_widget_set_size_request(sw, 440, 90);
	p->log_view = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(p->log_view), FALSE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(p->log_view), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(p->log_view), 6);
	p->log = gtk_text_view_get_buffer(GTK_TEXT_VIEW(p->log_view));
	gtk_container_add(GTK_CONTAINER(sw), p->log_view);
	gtk_container_add(GTK_CONTAINER(p->expander), sw);
	gtk_box_pack_start(GTK_BOX(body), p->expander, FALSE, FALSE, 0);
	p->done_btn = sheet_button(s, "Done", TRUE, on_done, p);
	rebuild(p);
	sheet_show(s);
}
