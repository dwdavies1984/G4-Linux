/* SPDX-License-Identifier: GPL-2.0-or-later */
/* burn.c: Burn. A disc image (.iso, .img) to a CD-R, CD-RW, DVD-R or DVD+R/RW, through
 * the helper (cdrskin), which then reads the disc back and compares it with the image.
 *
 * The speed defaults to the slowest the drive offers for the disc in it. A disc burned
 * slowly is one more drives can read: on 15 December 2026 a 12-inch PowerBook's Combo
 * drive couldn't read a DVD-R burned at full speed, but read one burned at 4x. A
 * rewritable disc that isn't blank is erased first. */
#include "diskutil.h"
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

Item *burn_drive(const Item *selected)
{
	const Item *d = item_disk(selected);
	if (d && d->optical)
		return (Item *)d;
	GPtrArray *disks = model_disks();
	for (guint i = 0; disks && i < disks->len; i++) {
		Item *x = disks->pdata[i];
		if (x->optical && !x->system)
			return x;
	}
	return NULL;
}

typedef struct {
	Sheet *sheet;
	char *key, *device, *drive_name, *image, *image_name;
	guint64 image_size;
	GtkWidget *disc, *speed, *blank, *verify, *eject, *burn_btn, *check_btn, *problem;
	gboolean present, is_blank, rw, info_done;
	guint64 free_bytes;
	char *media, *status;
	GPtrArray *speeds;   /* "4", "2.4": times 1x */
	Job *job;
	gboolean cancelled;
	/* What was chosen, kept once the form has gone */
	char *speed_x;
	gboolean do_blank, do_verify, do_eject;
} Burn;

static void burn_free(Burn *b)
{
	g_free(b->key);
	g_free(b->device);
	g_free(b->drive_name);
	g_free(b->image);
	g_free(b->image_name);
	g_free(b->media);
	g_free(b->status);
	g_free(b->speed_x);
	if (b->speeds)
		g_ptr_array_free(b->speeds, TRUE);
	g_free(b);
}

/* ---- Looking at the disc ---- */

static void on_info_line(char kind, const char *text, double frac, gpointer u)
{
	(void)frac;
	Burn *b = u;
	if (kind != 'I')
		return;
	if (g_str_has_prefix(text, "present "))
		b->present = atoi(text + 8) != 0;
	else if (g_str_has_prefix(text, "media ")) {
		g_free(b->media);
		/* "DVD-R sequential recording" says more than people need */
		b->media = g_strdup(text + 6);
		char *sp = strstr(b->media, " sequential");
		if (!sp)
			sp = strstr(b->media, " restricted");
		if (sp)
			*sp = 0;
	} else if (g_str_has_prefix(text, "status ")) {
		g_free(b->status);
		b->status = g_strdup(text + 7);
		b->is_blank = !strcmp(b->status, "blank");
	} else if (g_str_has_prefix(text, "rewritable "))
		b->rw = atoi(text + 11) != 0;
	else if (g_str_has_prefix(text, "free "))
		b->free_bytes = g_ascii_strtoull(text + 5, NULL, 10);
	else if (g_str_has_prefix(text, "speed ")) {
		char x[16];
		if (sscanf(text + 6, "%15s", x) == 1)
			g_ptr_array_add(b->speeds, g_strdup(x));
	}
}

static void update_ready(Burn *b);

static void on_info_done(gboolean ok, const char *why, gpointer u)
{
	Burn *b = u;
	b->job = NULL;
	if (b->cancelled) {
		burn_free(b);
		return;
	}
	b->info_done = TRUE;
	gtk_widget_set_sensitive(b->check_btn, TRUE);
	if (!ok) {
		gtk_label_set_text(GTK_LABEL(b->disc), why ? why : "The drive couldn't be asked about its disc.");
		gtk_widget_set_sensitive(b->burn_btn, FALSE);
		return;
	}
	if (!b->present) {
		gtk_label_set_text(GTK_LABEL(b->disc), "No disc");
		gtk_label_set_text(GTK_LABEL(b->problem), "Put a blank CD-R or DVD-R (or a rewritable disc) in the drive, then click "
							  "Check Again.");
		gtk_widget_show(b->problem);
		gtk_widget_set_sensitive(b->burn_btn, FALSE);
		return;
	}
	g_autofree char *fr = b->free_bytes ? fmt_size(b->free_bytes) : NULL;
	g_autofree char *desc = g_strdup_printf("%s, %s%s%s", b->media ? b->media : "Disc",
						b->is_blank ? "blank" : b->status && !strcmp(b->status, "appendable") ? "partly burned" : "burned",
						fr && b->is_blank ? " — room for " : "", fr && b->is_blank ? fr : "");
	gtk_label_set_text(GTK_LABEL(b->disc), desc);
#ifdef TEST_HOOKS
	model_test_disc(desc);
#endif
	/* The speeds, slowest first: the slowest is chosen. */
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(b->speed));
	for (guint i = 0; i < b->speeds->len; i++) {
		const char *x = b->speeds->pdata[i];
		g_autofree char *label = g_strdup_printf("%s×%s", x, i == 0 ? " (slowest)" : i == b->speeds->len - 1 ? " (fastest)" : "");
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(b->speed), x, label);
	}
	if (!b->speeds->len)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(b->speed), "0", "The slowest the drive offers");
	gtk_combo_box_set_active(GTK_COMBO_BOX(b->speed), 0);
	gtk_widget_set_sensitive(b->speed, TRUE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b->blank), !b->is_blank && b->rw);
	gtk_widget_set_visible(b->blank, !b->is_blank && b->rw);
	update_ready(b);
}

static void ask_disc(Burn *b)
{
	gtk_label_set_text(GTK_LABEL(b->disc), "Looking at the disc…");
	gtk_widget_hide(b->problem);
	gtk_widget_set_sensitive(b->burn_btn, FALSE);
	gtk_widget_set_sensitive(b->check_btn, FALSE);
	gtk_widget_set_sensitive(b->speed, FALSE);
	b->present = b->is_blank = b->rw = FALSE;
	b->free_bytes = 0;
	g_ptr_array_set_size(b->speeds, 0);
	const char *args[] = {"disc-info", b->device, NULL};
	b->job = helper_run(args, NULL, on_info_line, on_info_done, b);
}

static void update_ready(Burn *b)
{
	const char *problem = NULL;
	gboolean blank_first = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(b->blank));
	g_autofree char *big = NULL;
	if (!b->present)
		problem = "Put a blank disc in the drive, then click Check Again.";
	else if (!b->is_blank && !b->rw)
		problem = "This disc has been burned already, and it isn't rewritable. Put in a blank one, then click Check Again.";
	else if (!b->is_blank && !blank_first)
		problem = "The disc isn't blank: tick “Erase the disc first” to burn it.";
	else if (b->is_blank && b->free_bytes && b->image_size > b->free_bytes) {
		g_autofree char *a = fmt_size(b->image_size), *f = fmt_size(b->free_bytes);
		big = g_strdup_printf("The image (%s) is bigger than this disc holds (%s): use a %s.", a, f,
				      b->media && g_str_has_prefix(b->media, "CD") ? "DVD" : "bigger disc");
		problem = big;
	}
	gtk_label_set_text(GTK_LABEL(b->problem), problem ? problem : "");
	gtk_widget_set_visible(b->problem, problem != NULL);
	gtk_widget_set_sensitive(b->burn_btn, problem == NULL && b->info_done);
}

static void on_blank_toggled(GtkToggleButton *t, gpointer u)
{
	(void)t;
	update_ready(u);
}

static void on_check_again(GtkButton *btn, gpointer u)
{
	(void)btn;
	Burn *b = u;
	if (!b->job)
		ask_disc(b);
}

/* ---- Burning ---- */

static void on_burn_line(char kind, const char *text, double frac, gpointer u)
{
	Burn *b = u;
	if (kind == 'P')
		sheet_set_progress(b->sheet, frac, text);
	else if (kind == 'L')
		sheet_log(b->sheet, "%s", text);
}

static void on_burn_done(gboolean ok, const char *why, gpointer u)
{
	Burn *b = u;
	b->job = NULL;
	gboolean verified = b->do_verify;
	if (ok) {
		sheet_log(b->sheet, "Burn completed successfully.");
		g_autofree char *t = verified ? g_strdup_printf("“%s” was burned to the %s and read back: every byte matches the image. "
							       "Click Done to continue.", b->image_name, b->media ? b->media : "disc")
					      : g_strdup_printf("“%s” was burned to the %s. Click Done to continue.", b->image_name,
								b->media ? b->media : "disc");
		sheet_done(b->sheet, TRUE, "The disc is burned.", t);
	} else if (why) {
		sheet_log(b->sheet, "Burning failed: %s", why);
		sheet_done(b->sheet, FALSE, "The disc couldn't be burned.", why);
		sheet_show_details(b->sheet, TRUE);
	} else {
		sheet_log(b->sheet, "Stopped.");
		sheet_done(b->sheet, FALSE, "Burning was stopped.",
			   "A CD-R or DVD-R stopped part-way can't be used again; a rewritable disc can be erased and burned again.");
	}
	model_refresh();
	burn_free(b);
}

static void stop(Sheet *s, gpointer u)
{
	(void)s;
	Burn *b = u;
	sheet_log(b->sheet, "Stopping.");
	if (b->job)
		job_cancel(b->job);
}

static void burn_now(Burn *b)
{
	g_autoptr(GPtrArray) a = g_ptr_array_new();
	g_ptr_array_add(a, (gpointer) "burn");
	g_ptr_array_add(a, b->device);
	g_ptr_array_add(a, b->speed_x);
	if (b->do_blank)
		g_ptr_array_add(a, (gpointer) "blank");
	if (b->do_verify)
		g_ptr_array_add(a, (gpointer) "verify");
	if (b->do_eject)
		g_ptr_array_add(a, (gpointer) "eject");
#ifdef TEST_HOOKS
	if (g_getenv("G4_DISKUTIL_TEST_SIMULATE"))
		g_ptr_array_add(a, (gpointer) "simulate");
#endif
	g_ptr_array_add(a, NULL);
	sheet_set_progress(b->sheet, -1, "Waiting for permission");
	sheet_on_stop(b->sheet, stop, b);
	/* The image goes to the helper as its input, opened by us. */
	b->job = helper_run((const char *const *)a->pdata, b->image, on_burn_line, on_burn_done, b);
}

static void burn_unmounted(gboolean ok, const char *why, gpointer u)
{
	Burn *b = u;
	if (!ok) {
		on_burn_done(FALSE, why ? why : "The disc couldn't be unmounted.", b);
		return;
	}
	burn_now(b);
}

static void on_burn(Sheet *s, gpointer u)
{
	Burn *b = u;
	/* Keep the choices: the form goes when the progress shows. */
	const char *speed = gtk_combo_box_get_active_id(GTK_COMBO_BOX(b->speed));
	b->speed_x = g_strdup(speed ? speed : "0");
	b->do_blank = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(b->blank)) && gtk_widget_get_visible(b->blank);
	b->do_verify = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(b->verify));
	b->do_eject = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(b->eject));
	gboolean blank_first = b->do_blank, verify = b->do_verify;
	const char *spd = b->speed_x;
	g_autofree char *title = g_strdup_printf("Burning “%s”…", b->image_name);
	sheet_progress(s, title);
	g_autofree char *size = fmt_size(b->image_size);
	sheet_log(s, "Burning “%s” (%s) to the %s in “%s”, at %s%s%s.", b->image_name, size, b->media ? b->media : "disc",
		  b->drive_name, strcmp(spd, "0") ? spd : "the slowest speed", strcmp(spd, "0") ? "×" : "",
		  blank_first ? ", erasing it first" : "");
	if (verify)
		sheet_log(s, "Then reading the disc back, to check every byte.");
	const Item *d = model_find(b->key);
	if (d && !d->test)
		unmount_all(d, burn_unmounted, b);
	else
		burn_now(b);
}

static void on_cancel(Sheet *s, gpointer u)
{
	Burn *b = u;
	sheet_close(s);
	/* A disc-info still running is stopped; its end frees b. */
	if (b->job) {
		b->cancelled = TRUE;
		job_cancel(b->job);
	} else
		burn_free(b);
}

void burn_start(const Item *selected)
{
	Item *d = burn_drive(selected);
	if (!d || window_is_busy())
		return;
	g_autofree char *image = choose_file("Choose a Disc Image to Burn", GTK_FILE_CHOOSER_ACTION_OPEN, NULL);
	if (!image)
		return;
	GStatBuf st;
	if (g_stat(image, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0) {
		show_error("That image can't be burned.", "It isn't a file with anything in it.");
		return;
	}
	Burn *b = g_new0(Burn, 1);
	b->key = item_key(d);
	b->device = g_strdup(d->device);
	b->drive_name = g_strdup(d->name);
	b->image = g_strdup(image);
	b->image_name = g_path_get_basename(image);
	b->image_size = (guint64)st.st_size;
	b->speeds = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *title = g_strdup_printf("Burn “%s” to a disc?", b->image_name);
	g_autofree char *size = fmt_size(b->image_size);
	g_autofree char *text = g_strdup_printf("“%s” (%s) will be burned to the disc in “%s”.", b->image_name, size, d->name);
	Sheet *s = sheet_new(d, title, text);
	b->sheet = s;
	GtkWidget *drow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	b->disc = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(b->disc), 0);
	gtk_label_set_ellipsize(GTK_LABEL(b->disc), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(drow), b->disc, TRUE, TRUE, 0);
	b->check_btn = gtk_button_new_with_label("Check Again");
	g_signal_connect(b->check_btn, "clicked", G_CALLBACK(on_check_again), b);
	gtk_box_pack_end(GTK_BOX(drow), b->check_btn, FALSE, FALSE, 0);
	sheet_form_row(s, "Disc:", drow);
	b->speed = gtk_combo_box_text_new();
	sheet_form_row(s, "Speed:", b->speed);
	b->blank = gtk_check_button_new_with_label("Erase the disc first (it isn't blank)");
	g_signal_connect(b->blank, "toggled", G_CALLBACK(on_blank_toggled), b);
	gtk_widget_set_no_show_all(b->blank, TRUE);
	sheet_form_row(s, "", b->blank);
	b->verify = gtk_check_button_new_with_label("Verify the disc after burning (read it back and compare)");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b->verify), TRUE);
	sheet_form_row(s, "", b->verify);
	b->eject = gtk_check_button_new_with_label("Eject the disc when it's done");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b->eject), !d->test);
	sheet_form_row(s, "", b->eject);
	b->problem = sheet_note(s, "");
	gtk_style_context_add_class(gtk_widget_get_style_context(b->problem), "du-error");
	gtk_widget_set_no_show_all(b->problem, TRUE);
	sheet_note(s, "The slowest speed is chosen, as a disc burned slowly is one more drives can read: a 12-inch "
		      "PowerBook's Combo drive reads DVD-Rs burned at 4× but not always those burned faster.");
	sheet_button(s, "Cancel", FALSE, on_cancel, b);
	b->burn_btn = sheet_button(s, "Burn", TRUE, on_burn, b);
	sheet_show(s);
	ask_disc(b);
}
