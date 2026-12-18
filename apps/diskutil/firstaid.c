/* SPDX-License-Identifier: GPL-2.0-or-later */
/* firstaid.c: First Aid. Checks a volume's file system (or each on a disk) for errors and
 * repairs what it can, unmounting it first and mounting it again after, with a log of
 * what it did. Through udisks's Check and Repair for the file systems it knows (MS-DOS,
 * ExFAT, ext4 and others); through the helper's fsck for Mac OS Extended and Standard,
 * which udisks doesn't, on removable disks. */
#include "diskutil.h"
#include <string.h>

/* What udisks (libblockdev) can check and repair, and what the helper can. */
static gboolean udisks_checks(const char *fs)
{
	static const char *const kinds[] = {"vfat", "exfat", "ext2", "ext3", "ext4", "xfs", "btrfs", "ntfs", "f2fs"};
	for (guint i = 0; fs && i < G_N_ELEMENTS(kinds); i++)
		if (!strcmp(fs, kinds[i]))
			return TRUE;
	return FALSE;
}

static gboolean helper_checks(const char *fs)
{
	return fs && ((!strcmp(fs, "hfsplus") && have_tool("fsck.hfsplus")) || (!strcmp(fs, "hfs") && have_tool("hfsck")));
}

static gboolean checkable(const Item *v, const Item *d)
{
	if (!v->fstype || !v->usage || strcmp(v->usage, "filesystem") || v->locked || v->hidden)
		return FALSE;
	return udisks_checks(v->fstype) || (helper_checks(v->fstype) && helper_can_write(d));
}

gboolean first_aid_possible(const Item *it, const char **why)
{
	*why = NULL;
	if (!it)
		return FALSE;
	const Item *d = item_disk(it);
	if (it->locked || (it->is_disk && d->system)) {
		*why = it->root || (it->is_disk && d->system)
			   ? "G4 Linux is running from this disk. It checks its startup volume itself each time the Mac starts up."
			   : it->locked;
		return FALSE;
	}
	if (d->optical) {
		*why = "Discs can't be repaired: what's burned on them is there for good.";
		return FALSE;
	}
	if (it->read_only || d->read_only) {
		*why = "It's read-only, so First Aid can't repair it.";
		return FALSE;
	}
	if (!it->is_disk) {
		if (checkable(it, d))
			return TRUE;
		*why = it->fstype && !strcmp(it->fstype, "swap") ? "This is swap space: there's no file system to check."
		     : it->fstype && (!strcmp(it->fstype, "hfsplus") || !strcmp(it->fstype, "hfs")) && helper_can_write(d)
			 ? "Checking Mac OS Extended needs fsck.hfsplus (diskdev_cmds), which isn't installed."
			 : it->fstype ? "First Aid can't check this kind of volume." : "There's no file system on it to check.";
		return FALSE;
	}
	for (guint i = 0; i < it->kids->len; i++)
		if (checkable(it->kids->pdata[i], d))
			return TRUE;
	*why = "There's no volume on this disk that First Aid can check.";
	return FALSE;
}

typedef struct {
	char *path, *device, *name, *fstype;
	gboolean was_mounted, helper;
} Target;

typedef struct {
	Sheet *sheet;
	GPtrArray *targets;  /* Target* */
	guint next;
	Target *cur;
	char *title_name;
	int ok, repaired, failed;
	Job *job;
	char *helper_result;
} Aid;

static void target_free(gpointer p)
{
	Target *t = p;
	g_free(t->path);
	g_free(t->device);
	g_free(t->name);
	g_free(t->fstype);
	g_free(t);
}

static void aid_free(Aid *a)
{
	g_ptr_array_free(a->targets, TRUE);
	g_free(a->title_name);
	g_free(a->helper_result);
	g_free(a);
}

static void next_target(Aid *a);

static void finish_target(Aid *a, const char *verdict, gboolean ok)
{
	Target *t = a->cur;
	sheet_log(a->sheet, "%s", verdict);
	if (!ok)
		a->failed++;
	if (t->was_mounted)
		mount_volume_path(t->path, NULL, NULL);
	next_target(a);
}

/* ---- Through udisks ---- */

static void on_rechecked(GObject *src, GAsyncResult *res, gpointer u)
{
	Aid *a = u;
	g_autoptr(GError) e = NULL;
	gboolean consistent = FALSE;
	if (!udisks_filesystem_call_check_finish(UDISKS_FILESYSTEM(src), &consistent, res, &e) || !consistent) {
		finish_target(a, "First Aid repaired some problems, but found others it couldn't. Copy what matters off this volume, "
				 "then erase it.", FALSE);
		return;
	}
	a->repaired++;
	g_autofree char *m = g_strdup_printf("The volume “%s” was repaired, and appears to be OK now.", a->cur->name);
	finish_target(a, m, TRUE);
}

static void on_repaired(GObject *src, GAsyncResult *res, gpointer u)
{
	Aid *a = u;
	g_autoptr(GError) e = NULL;
	gboolean repaired = FALSE;
	if (!udisks_filesystem_call_repair_finish(UDISKS_FILESYSTEM(src), &repaired, res, &e)) {
		g_autofree char *why = udisks_error(e);
		g_autofree char *m = g_strdup_printf("It couldn't be repaired: %s", why ? why : "stopped.");
		finish_target(a, m, FALSE);
		return;
	}
	sheet_log(a->sheet, "Checking again.");
	udisks_filesystem_call_check(UDISKS_FILESYSTEM(src), no_options(), NULL, on_rechecked, a);
}

static void run_helper_on(Aid *a);

static void on_checked(GObject *src, GAsyncResult *res, gpointer u)
{
	Aid *a = u;
	g_autoptr(GError) e = NULL;
	gboolean consistent = FALSE;
	if (!udisks_filesystem_call_check_finish(UDISKS_FILESYSTEM(src), &consistent, res, &e)) {
		/* udisks can't check this one after all: the helper may. */
		if (g_error_matches(e, UDISKS_ERROR, UDISKS_ERROR_NOT_SUPPORTED) && helper_checks(a->cur->fstype)) {
			run_helper_on(a);
			return;
		}
		g_autofree char *why = udisks_error(e);
		g_autofree char *m = g_strdup_printf("It couldn't be checked: %s", why ? why : "stopped.");
		finish_target(a, m, FALSE);
		return;
	}
	if (consistent) {
		a->ok++;
		g_autofree char *m = g_strdup_printf("The volume “%s” appears to be OK.", a->cur->name);
		finish_target(a, m, TRUE);
		return;
	}
	sheet_log(a->sheet, "Problems were found. Repairing the file system.");
	sheet_set_progress(a->sheet, -1, "Repairing");
	udisks_filesystem_call_repair(UDISKS_FILESYSTEM(src), no_options(), NULL, on_repaired, a);
}

/* ---- Through the helper ---- */

static void on_helper_line(char kind, const char *text, double frac, gpointer u)
{
	(void)frac;
	Aid *a = u;
	if (kind == 'L')
		sheet_log(a->sheet, "%s", text);
	else if (kind == 'I' && g_str_has_prefix(text, "result ")) {
		g_free(a->helper_result);
		a->helper_result = g_strdup(text + 7);
	}
}

static void on_helper_done(gboolean ok, const char *why, gpointer u)
{
	Aid *a = u;
	a->job = NULL;
	if (!ok) {
		g_autofree char *m = g_strdup_printf("It couldn't be checked: %s", why ? why : "stopped.");
		finish_target(a, m, FALSE);
		return;
	}
	const char *r = a->helper_result ? a->helper_result : "";
	g_autofree char *m = NULL;
	if (!strcmp(r, "ok")) {
		a->ok++;
		m = g_strdup_printf("The volume “%s” appears to be OK.", a->cur->name);
	} else if (!strcmp(r, "repaired")) {
		a->repaired++;
		m = g_strdup_printf("Problems were found on “%s”, and repaired.", a->cur->name);
	} else
		m = g_strdup("First Aid found problems it couldn't repair. Copy what matters off this volume, then erase it.");
	finish_target(a, m, !strcmp(r, "ok") || !strcmp(r, "repaired"));
}

static void run_helper_on(Aid *a)
{
	sheet_log(a->sheet, "Checking and repairing the file system (%s) with fsck.", fs_name(a->cur->fstype, NULL));
	const char *args[] = {"first-aid", a->cur->device, "repair", NULL};
	g_free(a->helper_result);
	a->helper_result = NULL;
	a->job = helper_run(args, NULL, on_helper_line, on_helper_done, a);
}

/* ---- One volume after another ---- */

static void on_unmounted(gboolean ok, const char *why, gpointer u)
{
	Aid *a = u;
	if (!ok) {
		g_autofree char *m = g_strdup_printf("“%s” couldn't be unmounted, so it wasn't checked. %s", a->cur->name, why ? why : "");
		a->cur->was_mounted = FALSE;
		finish_target(a, m, FALSE);
		return;
	}
	if (a->cur->was_mounted)
		sheet_log(a->sheet, "Volume was unmounted.");
	if (a->cur->helper) {
		run_helper_on(a);
		return;
	}
	UDisksObject *o = udisks_client_peek_object(model_client(), a->cur->path);
	UDisksFilesystem *fs = o ? udisks_object_peek_filesystem(o) : NULL;
	if (!fs) {
		finish_target(a, "The volume has gone: is the disk still plugged in?", FALSE);
		return;
	}
	sheet_log(a->sheet, "Checking the file system (%s).", fs_name(a->cur->fstype, NULL));
	set_proxy_timeout(fs);
	udisks_filesystem_call_check(fs, no_options(), NULL, on_checked, a);
}

static void next_target(Aid *a)
{
	if (a->next >= a->targets->len) {
		gboolean ok = !a->failed;
		const char *title = ok ? "First Aid process is complete." : "First Aid found problems.";
		g_autofree char *text = NULL;
		if (ok && a->repaired)
			text = g_strdup_printf("Problems on “%s” were repaired. Click Done to continue.", a->title_name);
		else if (ok)
			text = g_strdup_printf("“%s” appears to be OK. Click Done to continue.", a->title_name);
		else
			text = g_strdup("Not everything could be checked or repaired: see the details.");
		sheet_log(a->sheet, "%s", ok ? "Operation successful." : "Operation finished with problems.");
		sheet_done(a->sheet, ok, title, text);
		if (!ok)
			sheet_show_details(a->sheet, TRUE);
		model_refresh();
		aid_free(a);
		return;
	}
	a->cur = a->targets->pdata[a->next++];
	sheet_set_progress(a->sheet, (double)(a->next - 1) / a->targets->len, NULL);
	sheet_set_progress(a->sheet, -1, "Checking");
	sheet_log(a->sheet, "%sRunning First Aid on “%s” (%s).", a->next > 1 ? "\n" : "", a->cur->name, a->cur->device);
	Item *v = model_find(a->cur->device);
	if (!v) {
		finish_target(a, "The volume has gone: is the disk still plugged in?", FALSE);
		return;
	}
	if (a->cur->was_mounted)
		sheet_log(a->sheet, "Unmounting “%s”.", a->cur->name);
	unmount_all(v, on_unmounted, a);
}

static void on_run(Sheet *s, gpointer u)
{
	Aid *a = u;
	g_autofree char *title = g_strdup_printf("Running First Aid on “%s”…", a->title_name);
	sheet_progress(s, title);
	sheet_show_details(s, TRUE);
	next_target(a);
}

static void on_cancel(Sheet *s, gpointer u)
{
	sheet_close(s);
	aid_free(u);
}

static void add_target(Aid *a, const Item *v, const Item *d)
{
	Target *t = g_new0(Target, 1);
	t->path = g_strdup(v->path);
	t->device = g_strdup(v->whole_fs ? d->device : v->device);
	t->name = g_strdup(v->name);
	t->fstype = g_strdup(v->fstype);
	t->was_mounted = v->mount != NULL;
	t->helper = !udisks_checks(v->fstype);
	g_ptr_array_add(a->targets, t);
}

void first_aid_start(const Item *it)
{
	const char *why;
	if (!first_aid_possible(it, &why) || window_is_busy())
		return;
	const Item *d = item_disk(it);
	Aid *a = g_new0(Aid, 1);
	a->targets = g_ptr_array_new_with_free_func(target_free);
	a->title_name = g_strdup(it->name);
	if (it->is_disk) {
		for (guint i = 0; i < it->kids->len; i++)
			if (checkable(it->kids->pdata[i], d))
				add_target(a, it->kids->pdata[i], d);
	} else
		add_target(a, it, d);
	g_autofree char *title = g_strdup_printf("Run First Aid on “%s”?", it->name);
	g_autofree char *text = it->is_disk
		? g_strdup_printf("First Aid checks each volume on “%s” for errors, and repairs them if it can. Each is unmounted "
				  "while it's checked, then mounted again.", it->name)
		: g_strdup_printf("First Aid checks “%s” for errors, and repairs them if it can. It's unmounted while it's "
				  "checked, then mounted again.", it->name);
	Sheet *s = sheet_new(it, title, text);
	a->sheet = s;
	sheet_button(s, "Cancel", FALSE, on_cancel, a);
	sheet_button(s, "Run", TRUE, on_run, a);
	sheet_show(s);
}
