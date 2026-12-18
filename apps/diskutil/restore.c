/* SPDX-License-Identifier: GPL-2.0-or-later */
/* restore.c: Restore. Writes a disk image, byte for byte, over a USB stick, card or
 * external disk, then reads it back and compares (through the helper, as the image is
 * written raw, which udisks doesn't do). This is how a G4 Linux start-up stick is made
 * from the .iso: the sheet ends by saying how to start a G4 from it in Open Firmware,
 * as the website's guide does. */
#include "diskutil.h"
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

gboolean restore_possible(const Item *it, const char **why)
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
		*why = "To put an image on a disc, use Burn.";
		return FALSE;
	}
	if (!helper_can_write(d)) {
		*why = d->loop ? "Restore writes to USB sticks, cards and external disks, not disk images."
			       : "Restore writes to USB sticks, cards and external disks only.";
		return FALSE;
	}
	if (d->read_only) {
		*why = "This disk is locked (read-only).";
		return FALSE;
	}
	if (!d->has_media) {
		*why = "There's no disk in it.";
		return FALSE;
	}
	return TRUE;
}

typedef struct {
	Sheet *sheet;
	GtkWidget *verify;
	char *key, *device, *disk_name, *image, *image_name;
	guint64 image_size;
	gboolean do_verify;
	Job *job;
} Restore;

static void restore_free(Restore *r)
{
	g_free(r->key);
	g_free(r->device);
	g_free(r->disk_name);
	g_free(r->image);
	g_free(r->image_name);
	g_free(r);
}

/* How to start a G4 from the stick (the website's guide, site/data/site.json). */
static void startup_note(Restore *r)
{
	GtkWidget *l = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(l),
			     "<b>To start a G4 from this stick</b>\n"
			     "Plug it into the G4 and restart it, holding Command-Option-O-F as it chimes. At Open Firmware's "
			     "prompt, type\n\n<tt>   boot ud:,\\\\:tbxi</tt>\n\nand press Return. Choose “try it” in the menu, and "
			     "G4 Linux starts from the stick.\n\n"
			     "If Open Firmware says it can't open <tt>ud</tt>, type <tt>devalias</tt> to see the USB ports, and "
			     "boot from the one the stick is in, such as <tt>boot usb1/disk@1:,\\\\:tbxi</tt>.");
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 58);
	gtk_label_set_selectable(GTK_LABEL(l), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "du-howto");
	gtk_box_pack_start(GTK_BOX(sheet_extra(r->sheet)), l, FALSE, FALSE, 4);
	gtk_widget_show(l);
}

static gboolean looks_bootable(const char *name)
{
	g_autofree char *low = g_ascii_strdown(name, -1);
	return g_str_has_suffix(low, ".iso") || strstr(low, "g4linux") || strstr(low, "g4-linux");
}

static void on_line(char kind, const char *text, double frac, gpointer u)
{
	Restore *r = u;
	if (kind == 'P')
		sheet_set_progress(r->sheet, frac, text);
	else if (kind == 'L')
		sheet_log(r->sheet, "%s", text);
}

static void on_done(gboolean ok, const char *why, gpointer u)
{
	Restore *r = u;
	r->job = NULL;
	if (ok) {
		sheet_log(r->sheet, "Restore process is complete.");
		g_autofree char *t = r->do_verify
			? g_strdup_printf("“%s” now holds “%s”, read back and checked byte for byte.", r->disk_name, r->image_name)
			: g_strdup_printf("“%s” now holds “%s”.", r->disk_name, r->image_name);
		sheet_done(r->sheet, TRUE, "Restore process is complete.", t);
		if (looks_bootable(r->image_name))
			startup_note(r);
		window_select(r->device);
	} else if (why) {
		sheet_log(r->sheet, "Restore process has failed: %s", why);
		sheet_done(r->sheet, FALSE, "Restore process has failed.", why);
		sheet_show_details(r->sheet, TRUE);
	} else {
		sheet_log(r->sheet, "Stopped.");
		sheet_done(r->sheet, FALSE, "Restoring was stopped.", "The disk holds only part of the image: restore or erase it "
									"again before using it.");
	}
	model_refresh();
	restore_free(r);
}

static void stop(Sheet *s, gpointer u)
{
	(void)s;
	Restore *r = u;
	if (r->job)
		job_cancel(r->job);
}

static void on_unmounted(gboolean ok, const char *why, gpointer u)
{
	Restore *r = u;
	if (!ok) {
		on_done(FALSE, why ? why : "The disk couldn't be unmounted.", r);
		return;
	}
	sheet_set_progress(r->sheet, -1, "Waiting for permission");
	const char *args[] = {"restore", r->device, r->do_verify ? "verify" : NULL, NULL};
	sheet_on_stop(r->sheet, stop, r);
	r->job = helper_run(args, r->image, on_line, on_done, r);
}

static void on_restore(Sheet *s, gpointer u)
{
	Restore *r = u;
	r->do_verify = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(r->verify));
	g_autofree char *title = g_strdup_printf("Restoring “%s”…", r->disk_name);
	sheet_progress(s, title);
	g_autofree char *size = fmt_size(r->image_size);
	sheet_log(s, "Writing “%s” (%s) over “%s” (%s)%s.", r->image_name, size, r->disk_name, r->device,
		  r->do_verify ? ", then reading it back to check it" : "");
	sheet_set_progress(s, -1, "Unmounting");
	const Item *d = model_find(r->key);
	if (!d) {
		on_done(FALSE, "The disk has gone: is it still plugged in?", r);
		return;
	}
	unmount_all(d, on_unmounted, r);
}

static void on_cancel(Sheet *s, gpointer u)
{
	sheet_close(s);
	restore_free(u);
}

void restore_start(const Item *it)
{
	const char *why;
	if (!restore_possible(it, &why) || window_is_busy())
		return;
	const Item *d = item_disk(it);
	g_autofree char *ct = g_strdup_printf("Choose an Image to Restore to “%s”", d->name);
	g_autofree char *image = choose_file(ct, GTK_FILE_CHOOSER_ACTION_OPEN, NULL);
	if (!image)
		return;
	GStatBuf st;
	if (g_stat(image, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0) {
		show_error("That image can't be restored.", "It isn't a file with anything in it.");
		return;
	}
	g_autofree char *base = g_path_get_basename(image), *isz = fmt_size((guint64)st.st_size), *dsz = fmt_size(d->size);
	if ((guint64)st.st_size > d->size) {
		g_autofree char *t = g_strdup_printf("“%s” is too big for “%s”.", base, d->name);
		g_autofree char *m = g_strdup_printf("The image is %s, and the disk holds %s. Use a bigger one.", isz, dsz);
		show_error(t, m);
		return;
	}
	Restore *r = g_new0(Restore, 1);
	r->key = item_key(d);
	r->device = g_strdup(d->device);
	r->disk_name = g_strdup(d->name);
	r->image = g_strdup(image);
	r->image_name = g_strdup(base);
	r->image_size = (guint64)st.st_size;
	g_autofree char *model = d->vendor || d->model ? g_strstrip(g_strdup_printf("%s %s", d->vendor ? d->vendor : "", d->model ? d->model : ""))
						       : g_strdup(d->connection ? d->connection : "");
	g_autofree char *title = g_strdup_printf("Restore “%s” from “%s”?", d->name, base);
	g_autofree char *text = g_strdup_printf("Everything on “%s” (%s%s%s) will be erased, and replaced with what's in “%s” "
						"(%s). This can't be undone.", d->name, dsz, *model ? ", " : "", model, base, isz);
	Sheet *s = sheet_new(d, title, text);
	r->sheet = s;
	r->verify = gtk_check_button_new_with_label("Read the disk back afterwards, and check it matches the image");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->verify), TRUE);
	gtk_box_pack_start(GTK_BOX(sheet_body(s)), r->verify, FALSE, FALSE, 4);
	if (looks_bootable(base))
		sheet_note(s, "To make a G4 Linux start-up stick, restore it from the G4 Linux .iso: a G4 can then start up from "
			      "it through Open Firmware.");
	sheet_button(s, "Cancel", FALSE, on_cancel, r);
	sheet_button(s, "Restore", TRUE, on_restore, r);
	sheet_show(s);
}
