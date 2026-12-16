/* erase.c: Erase. A whole USB stick or card (a new partition map and one volume), one
 * volume, or a rewritable disc. A sheet asks first, naming the disk, its size and model,
 * and saying plainly that everything on it goes. Through udisks's Format where it can
 * (MS-DOS (FAT32), ExFAT and Linux (ext4), with a Master Boot Record or GUID map), so
 * polkit asks for the password; through the helper where udisks can't (an Apple
 * Partition Map, Mac OS Extended, discs), which pkexec asks for in the same way.
 *
 * Never the disk G4 Linux is running from, nor its bootstrap partition: they're locked
 * (model.c), the Erase button is greyed with the reason, and the helper refuses too. */
#include "diskutil.h"
#include <string.h>

typedef struct {
	const char *id, *name, *udisks, *dos_type, *gpt_type, *hint;
} Format;

static const Format formats[] = {
	{"fat32", "MS-DOS (FAT32)", "vfat", "0x0c", "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7",
	 "Every computer reads and writes it: Mac OS X, Windows and Linux. A file can be at most 4 GB."},
	{"exfat", "ExFAT", "exfat", "0x07", "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7",
	 "For big files, on newer computers: Windows, Linux and Mac OS X 10.6.5 or later (not on a G4)."},
	{"hfsplus", "Mac OS Extended", NULL, NULL, NULL,
	 "For Mac OS X on a PowerPC Mac. G4 Linux reads and writes it too (without journaling)."},
	{"ext4", "Linux (ext4)", "ext4", "0x83", "0fc63daf-8483-4772-8e79-3d69d8477de4",
	 "For G4 Linux and other Linux systems only: the fastest and safest for them."},
};

typedef struct {
	const char *id, *name, *udisks, *hint;
} Scheme;

static const Scheme schemes[] = {
	{"mbr", "Master Boot Record", "dos", "Works with almost every computer."},
	{"gpt", "GUID Partition Map", "gpt", "For newer computers (Intel Macs, newer PCs)."},
	{"apm", "Apple Partition Map", NULL, "For PowerPC Macs: a G4 can start up from it."},
};

/* A volume's name as each format allows it: FAT's are up to 11 capitals; ExFAT's 15
 * characters; ext4's 16 bytes; Mac OS Extended's 255 characters. */
char *volume_name_for(const char *fmt, const char *in)
{
	g_autofree char *s = g_strstrip(g_strdup(in ? in : ""));
	GString *o = g_string_new(NULL);
	if (!strcmp(fmt, "fat32")) {
		for (const char *c = s; *c && o->len < 11; c++) {
			unsigned char u = (unsigned char)*c;
			if (u >= 128 || u < 32)
				continue;
			if (strchr("\"*+,./:;<=>?[\\]|", u))
				u = '_';
			g_string_append_c(o, (char)g_ascii_toupper((char)u));
		}
		while (o->len && o->str[o->len - 1] == ' ')
			g_string_truncate(o, o->len - 1);
		if (!o->len)
			g_string_assign(o, "UNTITLED");
		return g_string_free(o, FALSE);
	}
	glong max = !strcmp(fmt, "exfat") ? 15 : !strcmp(fmt, "ext4") ? 16 : 255;
	glong n = 0;
	for (const char *c = s; *c && n < max; c = g_utf8_next_char(c), n++) {
		gunichar u = g_utf8_get_char_validated(c, -1);
		if (u == (gunichar)-1 || u == (gunichar)-2 || u < 32 || u == '/')
			break;
		char buf[8];
		int l = g_unichar_to_utf8(u == ':' && !strcmp(fmt, "hfsplus") ? '-' : u, buf);
		if (!strcmp(fmt, "ext4") && o->len + (gsize)l > 16)
			break;
		g_string_append_len(o, buf, l);
	}
	if (!o->len || o->str[0] == '-')
		g_string_assign(o, "Untitled");
	return g_string_free(o, FALSE);
}

/* Whether the helper may write to this disk: a removable one, as it insists. */
static gboolean helper_can(const Item *d)
{
	return (d->removable || d->media == MEDIA_STICK || d->media == MEDIA_CARD || d->media == MEDIA_EXTERNAL || d->test) &&
	       (!d->loop || d->test);
}

gboolean erase_possible(const Item *it, const char **why)
{
	*why = NULL;
	if (!it)
		return FALSE;
	const Item *d = item_disk(it);
	if (it->whole_fs)
		it = d;
	const char *lock = it->locked ? it->locked : it->is_disk ? d->locked : NULL;
	if (lock || d->system) {
		*why = lock ? lock : d->locked;
		return FALSE;
	}
	if (d->optical) {
		if (!d->has_media && !(d->test && d->disc)) {
			*why = "Put a rewritable disc (CD-RW or DVD±RW) in the drive.";
			return FALSE;
		}
		if (!d->disc || !strstr(d->disc, "RW")) {
			*why = "This disc can't be erased: only rewritable discs (CD-RW, DVD-RW, DVD+RW) can.";
			return FALSE;
		}
		if (!it->is_disk) {
			*why = "Choose the disc drive to erase the disc.";
			return FALSE;
		}
		return TRUE;
	}
	if (it->read_only || d->read_only) {
		*why = d->loop ? "This disk image was opened read-only." : "This disk is locked (read-only): check its lock switch.";
		return FALSE;
	}
	if (!d->has_media) {
		*why = "There's no disk in it.";
		return FALSE;
	}
	if (!it->is_disk && it->hidden) {
		*why = "This part of the disk can't be erased on its own.";
		return FALSE;
	}
	return TRUE;
}

/* ---- The task ---- */

typedef struct {
	Sheet *sheet;
	GtkWidget *name, *format, *scheme, *hint;
	gboolean disk, helper;
	char *key, *path, *device, *old_name, *fmt, *scheme_id, *label, *new_path, *new_device;
	const Format *f;
	const Scheme *sc;
	guint64 size;
	guint wait_id, waited;
	Job *job;
} Erase;

static void erase_free(Erase *e)
{
	if (e->wait_id)
		g_source_remove(e->wait_id);
	g_free(e->key);
	g_free(e->path);
	g_free(e->device);
	g_free(e->old_name);
	g_free(e->fmt);
	g_free(e->scheme_id);
	g_free(e->label);
	g_free(e->new_path);
	g_free(e->new_device);
	g_free(e);
}

static void finished(Erase *e, gboolean ok, const char *why)
{
	if (ok) {
		sheet_log(e->sheet, "Erase process is complete.");
		g_autofree char *t = g_strdup_printf("“%s” is ready to use. Click Done to continue.", e->label);
		sheet_done(e->sheet, TRUE, "Erase process is complete.", t);
		if (e->new_device)
			window_select(e->new_device);
	} else if (why) {
		sheet_log(e->sheet, "Erase process has failed: %s", why);
		sheet_done(e->sheet, FALSE, "Erase process has failed.", why);
		sheet_show_details(e->sheet, TRUE);
	} else {
		sheet_log(e->sheet, "Stopped.");
		sheet_done(e->sheet, FALSE, "Erasing was stopped.", "The disk may be left only partly erased: erase it again before using it.");
	}
	model_refresh();
	erase_free(e);
}

/* After erasing, mount the new volume, as the Mac does, so it's ready in Files. */
static void on_mounted(gboolean ok, const char *why, gpointer u)
{
	Erase *e = u;
	if (ok)
		sheet_log(e->sheet, "Mounted “%s”.", e->label);
	else if (why)
		sheet_log(e->sheet, "“%s” wasn't mounted: %s", e->label, why);
	finished(e, TRUE, NULL);
}

static gboolean wait_volume(gpointer u)
{
	Erase *e = u;
	UDisksClient *c = model_client();
	udisks_client_settle(c);
	UDisksObject *o = NULL;
	if (e->new_path)
		o = udisks_client_peek_object(c, e->new_path);
	else if (e->new_device) {
		g_autoptr(UDisksBlock) b = udisks_client_get_block_for_dev(c, 0);
		(void)b;
		GList *objs = g_dbus_object_manager_get_objects(udisks_client_get_object_manager(c));
		for (GList *l = objs; l; l = l->next) {
			UDisksBlock *bl = udisks_object_peek_block(UDISKS_OBJECT(l->data));
			if (bl && !g_strcmp0(udisks_block_get_device(bl), e->new_device)) {
				o = UDISKS_OBJECT(l->data);
				g_free(e->new_path);
				e->new_path = g_strdup(g_dbus_object_get_object_path(G_DBUS_OBJECT(o)));
			}
		}
		g_list_free_full(objs, g_object_unref);
		if (e->new_path)
			o = udisks_client_peek_object(c, e->new_path);
	}
	UDisksFilesystem *fs = o ? udisks_object_peek_filesystem(o) : NULL;
	if (!fs) {
		if (++e->waited < 50)
			return G_SOURCE_CONTINUE;
		e->wait_id = 0;
		sheet_log(e->sheet, "The new volume didn't appear in time to be mounted.");
		finished(e, TRUE, NULL);
		return G_SOURCE_REMOVE;
	}
	e->wait_id = 0;
	UDisksBlock *b = udisks_object_peek_block(o);
	g_free(e->new_device);
	e->new_device = g_strdup(udisks_block_get_device(b));
	model_refresh();
	mount_volume_path(e->new_path, on_mounted, e);
	return G_SOURCE_REMOVE;
}

static void then_mount(Erase *e)
{
	sheet_set_progress(e->sheet, 0.95, "Mounting the new volume");
	e->waited = 0;
	e->wait_id = g_timeout_add(200, wait_volume, e);
}

/* ---- Through udisks ---- */

static GVariant *format_options(Erase *e, guint64 size)
{
	GVariantBuilder b;
	g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
	g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(e->label));
	if (!strcmp(e->fmt, "ext4"))
		g_variant_builder_add(&b, "{sv}", "take-ownership", g_variant_new_boolean(TRUE));
	if (!strcmp(e->fmt, "fat32") && size >= 256ULL * 1024 * 1024) {
		const char *args[] = {"-F", "32", NULL};
		g_variant_builder_add(&b, "{sv}", "mkfs-args", g_variant_new_strv(args, -1));
	}
	return g_variant_builder_end(&b);
}

static void on_created(GObject *src, GAsyncResult *res, gpointer u)
{
	Erase *e = u;
	g_autoptr(GError) err = NULL;
	g_autofree char *created = NULL;
	if (!udisks_partition_table_call_create_partition_and_format_finish(UDISKS_PARTITION_TABLE(src), &created, res, &err)) {
		g_autofree char *why = udisks_error(err);
		finished(e, FALSE, why);
		return;
	}
	sheet_log(e->sheet, "Made the volume “%s” (%s).", e->label, e->f->name);
	e->new_path = g_strdup(created);
	then_mount(e);
}

static gboolean wait_table(gpointer u)
{
	Erase *e = u;
	UDisksClient *c = model_client();
	udisks_client_settle(c);
	UDisksObject *o = udisks_client_peek_object(c, e->path);
	UDisksPartitionTable *pt = o ? udisks_object_peek_partition_table(o) : NULL;
	if (!pt) {
		if (++e->waited < 50)
			return G_SOURCE_CONTINUE;
		e->wait_id = 0;
		finished(e, FALSE, "The new partition map didn't appear.");
		return G_SOURCE_REMOVE;
	}
	e->wait_id = 0;
	sheet_set_progress(e->sheet, 0.5, "Making the volume");
	sheet_log(e->sheet, "Making one volume across the disk, and formatting it as %s.", e->f->name);
	const char *type = !strcmp(e->sc->id, "gpt") ? e->f->gpt_type : e->f->dos_type;
	set_proxy_timeout(pt);
	/* From 1 MB in, as large as the disk allows (size 0: udisks makes it the largest). */
	udisks_partition_table_call_create_partition_and_format(pt, 1024 * 1024, 0, type, !strcmp(e->sc->id, "gpt") ? e->label : "",
								 no_options(), e->f->udisks, format_options(e, e->size), NULL,
								 on_created, e);
	return G_SOURCE_REMOVE;
}

static void on_formatted(GObject *src, GAsyncResult *res, gpointer u)
{
	Erase *e = u;
	g_autoptr(GError) err = NULL;
	if (!udisks_block_call_format_finish(UDISKS_BLOCK(src), res, &err)) {
		g_autofree char *why = udisks_error(err);
		finished(e, FALSE, why);
		return;
	}
	if (e->disk) {
		sheet_log(e->sheet, "Wrote a new %s.", e->sc->name);
		e->waited = 0;
		e->wait_id = g_timeout_add(200, wait_table, e);
	} else {
		sheet_log(e->sheet, "Formatted “%s” as %s.", e->label, e->f->name);
		e->new_path = g_strdup(e->path);
		then_mount(e);
	}
}

static void erase_with_udisks(Erase *e)
{
	UDisksObject *o = udisks_client_peek_object(model_client(), e->path);
	UDisksBlock *b = o ? udisks_object_peek_block(o) : NULL;
	if (!b) {
		finished(e, FALSE, "The disk has gone: is it still plugged in?");
		return;
	}
	set_proxy_timeout(b);
	if (e->disk) {
		sheet_set_progress(e->sheet, 0.2, "Writing a new partition map");
		sheet_log(e->sheet, "Erasing the disk, and writing a new %s.", e->sc->name);
		GVariantBuilder ob;
		g_variant_builder_init(&ob, G_VARIANT_TYPE_VARDICT);
		/* Clear what was there, so no old map or file system lingers. */
		g_variant_builder_add(&ob, "{sv}", "no-discard", g_variant_new_boolean(TRUE));
		udisks_block_call_format(b, e->sc->udisks, g_variant_builder_end(&ob), NULL, on_formatted, e);
	} else {
		sheet_set_progress(e->sheet, -1, "Formatting");
		sheet_log(e->sheet, "Formatting “%s” as %s, named %s.", e->old_name, e->f->name, e->label);
		GVariant *opts = format_options(e, e->size);
		UDisksPartition *p = o ? udisks_object_peek_partition(o) : NULL;
		const char *table_type = NULL;
		if (p) {
			UDisksObject *to = udisks_client_peek_object(model_client(), udisks_partition_get_table(p));
			UDisksPartitionTable *t = to ? udisks_object_peek_partition_table(to) : NULL;
			table_type = t ? udisks_partition_table_get_type_(t) : NULL;
		}
		/* The partition's type to match, where the map has types udisks can set. */
		if (table_type && (!strcmp(table_type, "dos") || !strcmp(table_type, "gpt"))) {
			GVariantDict dict;
			g_variant_dict_init(&dict, opts);
			g_variant_dict_insert(&dict, "update-partition-type", "b", TRUE);
			opts = g_variant_dict_end(&dict);
		}
		udisks_block_call_format(b, e->f->udisks, opts, NULL, on_formatted, e);
	}
}

/* ---- Through the helper ---- */

static void on_helper_line(char kind, const char *text, double frac, gpointer u)
{
	Erase *e = u;
	if (kind == 'P')
		sheet_set_progress(e->sheet, frac < 0 ? -1 : frac * 0.9, text);
	else if (kind == 'L')
		sheet_log(e->sheet, "%s", text);
	else if (kind == 'I' && g_str_has_prefix(text, "volume ")) {
		g_free(e->new_device);
		e->new_device = g_strdup(text + 7);
	}
}

static void on_helper_done(gboolean ok, const char *why, gpointer u)
{
	Erase *e = u;
	e->job = NULL;
	if (!ok) {
		finished(e, FALSE, why);
		return;
	}
	if (!strcmp(e->fmt, "hfsplus") || !e->new_device) {
		finished(e, TRUE, NULL);
		return;
	}
	then_mount(e);
}

static void stop(Sheet *s, gpointer u)
{
	(void)s;
	Erase *e = u;
	if (e->job)
		job_cancel(e->job);
}

static void erase_with_helper(Erase *e)
{
	sheet_set_progress(e->sheet, -1, "Waiting for permission");
	const char *args[] = {"erase", e->device, e->disk ? e->scheme_id : "-", e->fmt, e->label, NULL};
	sheet_on_stop(e->sheet, stop, e);
	e->job = helper_run(args, NULL, on_helper_line, on_helper_done, e);
}

static void on_unmounted(gboolean ok, const char *why, gpointer u)
{
	Erase *e = u;
	if (!ok) {
		g_autofree char *t = g_strdup_printf("It couldn't be unmounted. %s", why ? why : "");
		finished(e, why ? FALSE : FALSE, why ? t : NULL);
		return;
	}
	if (e->helper)
		erase_with_helper(e);
	else
		erase_with_udisks(e);
}

static void on_erase(Sheet *s, gpointer u)
{
	Erase *e = u;
	int fi = gtk_combo_box_get_active(GTK_COMBO_BOX(e->format));
	const char *fid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->format));
	for (guint i = 0; i < G_N_ELEMENTS(formats); i++)
		if (!g_strcmp0(fid, formats[i].id))
			e->f = &formats[i];
	(void)fi;
	e->fmt = g_strdup(e->f->id);
	e->sc = &schemes[0];
	if (e->scheme) {
		const char *sid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->scheme));
		for (guint i = 0; i < G_N_ELEMENTS(schemes); i++)
			if (!g_strcmp0(sid, schemes[i].id))
				e->sc = &schemes[i];
	}
	e->scheme_id = g_strdup(e->sc->id);
	e->label = volume_name_for(e->fmt, gtk_entry_get_text(GTK_ENTRY(e->name)));
	/* udisks makes MS-DOS, ExFAT and ext4 with an MBR or GUID map; the rest, the helper. */
	e->helper = !e->f->udisks || (e->disk && !e->sc->udisks);
	g_autofree char *title = g_strdup_printf("Erasing “%s”…", e->old_name);
	sheet_progress(s, title);
	if (e->disk)
		sheet_log(s, "Erasing “%s” (%s): a new %s, and one volume, %s, named “%s”.", e->old_name, e->device, e->sc->name,
			  e->f->name, e->label);
	else
		sheet_log(s, "Erasing the volume “%s” (%s) as %s, named “%s”.", e->old_name, e->device, e->f->name, e->label);
	sheet_set_progress(s, -1, "Unmounting");
	const Item *it = model_find(e->key);
	if (!it) {
		finished(e, FALSE, "The disk has gone: is it still plugged in?");
		return;
	}
	unmount_all(it, on_unmounted, e);
}

static void on_cancel(Sheet *s, gpointer u)
{
	sheet_close(s);
	erase_free(u);
}

static void update_hint(GtkComboBox *c, gpointer u)
{
	(void)c;
	Erase *e = u;
	const char *fid = gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->format));
	const char *sid = e->scheme ? gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->scheme)) : NULL;
	GString *h = g_string_new(NULL);
	for (guint i = 0; i < G_N_ELEMENTS(formats); i++)
		if (!g_strcmp0(fid, formats[i].id))
			g_string_append(h, formats[i].hint);
	for (guint i = 0; i < G_N_ELEMENTS(schemes); i++)
		if (!g_strcmp0(sid, schemes[i].id))
			g_string_append_printf(h, " %s: %s", schemes[i].name, schemes[i].hint);
	gtk_label_set_text(GTK_LABEL(e->hint), h->str);
	g_string_free(h, TRUE);
	/* FAT's names are capitals. */
	if (!g_strcmp0(fid, "fat32")) {
		g_autofree char *up = volume_name_for("fat32", gtk_entry_get_text(GTK_ENTRY(e->name)));
		if (strcmp(up, gtk_entry_get_text(GTK_ENTRY(e->name))))
			gtk_entry_set_text(GTK_ENTRY(e->name), up);
		gtk_entry_set_max_length(GTK_ENTRY(e->name), 11);
	} else
		gtk_entry_set_max_length(GTK_ENTRY(e->name), !g_strcmp0(fid, "exfat") ? 15 : !g_strcmp0(fid, "ext4") ? 16 : 0);
}

/* ---- Rewritable discs ---- */

static void on_blank_line(char kind, const char *text, double frac, gpointer u)
{
	Erase *e = u;
	if (kind == 'P')
		sheet_set_progress(e->sheet, frac, text);
	else if (kind == 'L')
		sheet_log(e->sheet, "%s", text);
}

static void on_blank_done(gboolean ok, const char *why, gpointer u)
{
	Erase *e = u;
	e->job = NULL;
	if (ok) {
		sheet_log(e->sheet, "The disc is blank.");
		sheet_done(e->sheet, TRUE, "The disc is erased.", "It's blank, ready to burn. Click Done to continue.");
		model_refresh();
		erase_free(e);
		return;
	}
	g_free(e->label);
	e->label = g_strdup("the disc");
	finished(e, FALSE, why);
}

static void on_blank(Sheet *s, gpointer u)
{
	Erase *e = u;
	sheet_progress(s, "Erasing the disc…");
	sheet_log(s, "Erasing the disc in “%s” (%s).", e->old_name, e->device);
	sheet_set_progress(s, -1, "Waiting for permission");
	const char *args[] = {"blank", e->device, NULL};
	e->job = helper_run(args, NULL, on_blank_line, on_blank_done, e);
}

void erase_start(const Item *it)
{
	const char *why;
	if (!erase_possible(it, &why) || window_is_busy())
		return;
	if (it->whole_fs)
		it = item_disk(it);
	const Item *d = item_disk(it);
	Erase *e = g_new0(Erase, 1);
	e->key = item_key(it);
	e->path = g_strdup(it->path);
	e->device = g_strdup(it->device);
	e->old_name = g_strdup(it->name);
	e->disk = it->is_disk;
	e->size = it->size;
	g_autofree char *size = fmt_size(it->size);
	g_autofree char *model = d->vendor || d->model ? g_strstrip(g_strdup_printf("%s %s", d->vendor ? d->vendor : "", d->model ? d->model : ""))
						       : g_strdup(d->name);

	if (d->optical) {
		g_autofree char *title = g_strdup_printf("Erase the %s in “%s”?", d->disc ? d->disc : "disc", d->name);
		Sheet *s = sheet_new(it, title,
				     "Everything on the disc will be erased, and can't be got back. Erasing takes a few minutes.");
		e->sheet = s;
		sheet_button(s, "Cancel", FALSE, on_cancel, e);
		sheet_button(s, "Erase", TRUE, on_blank, e);
		sheet_show(s);
		return;
	}

	g_autofree char *title = g_strdup_printf("Erase “%s”?", it->name);
	g_autofree char *text = NULL;
	if (it->is_disk)
		text = g_strdup_printf("Everything on “%s” (%s, %s) will be erased, and can't be got back. Give it a name, and "
				       "choose a format and a partition map.", it->name, size, model);
	else
		text = g_strdup_printf("Everything on the volume “%s” (%s, on %s) will be erased, and can't be got back. The "
				       "disk's other volumes are left as they are.", it->name, size, model);
	Sheet *s = sheet_new(it, title, text);
	e->sheet = s;
	e->name = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e->name), "Untitled");
	gtk_entry_set_activates_default(GTK_ENTRY(e->name), FALSE);
	sheet_form_row(s, "Name:", e->name);
	e->format = gtk_combo_box_text_new();
	gboolean helper_ok = helper_can(d);
	for (guint i = 0; i < G_N_ELEMENTS(formats); i++) {
		/* Mac OS Extended needs mkfs.hfsplus, and the helper (removable disks only). */
		if (!formats[i].udisks && (!helper_ok || !have_tool("mkfs.hfsplus")))
			continue;
		if (formats[i].udisks && !strcmp(formats[i].id, "exfat") && !have_tool("mkfs.exfat"))
			continue;
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e->format), formats[i].id, formats[i].name);
	}
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(e->format), "fat32");
	sheet_form_row(s, "Format:", e->format);
	if (it->is_disk) {
		e->scheme = gtk_combo_box_text_new();
		for (guint i = 0; i < G_N_ELEMENTS(schemes); i++) {
			if (!schemes[i].udisks && (!helper_ok || !have_tool("parted")))
				continue;
			gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e->scheme), schemes[i].id, schemes[i].name);
		}
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(e->scheme), "mbr");
		sheet_form_row(s, "Scheme:", e->scheme);
		g_signal_connect(e->scheme, "changed", G_CALLBACK(update_hint), e);
	}
	e->hint = sheet_note(s, "");
	g_signal_connect(e->format, "changed", G_CALLBACK(update_hint), e);
	update_hint(NULL, e);
	sheet_button(s, "Cancel", FALSE, on_cancel, e);
	sheet_button(s, "Erase", TRUE, on_erase, e);
	sheet_show(s);
	gtk_widget_grab_focus(e->name);
}
