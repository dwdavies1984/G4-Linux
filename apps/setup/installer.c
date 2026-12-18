/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-installer: Install G4 Linux, from the live CD's Dock. A window in the Mac
 * installer's shape: the steps down the left (Introduction, Licence, Destination,
 * Installation, Summary), each page on the right, Go Back and Continue at the bottom.
 *
 * It is a face on g4-install, which does the work as it always has (and still asks its
 * own questions in text, for Macs started with safe graphics):
 *
 *   sudo -n g4-install --probe      this Mac, its power, the disks and any Mac OS on them
 *   sudo -n g4-install --answers    the install: DISK, LAYOUT and CONFIRM on its standard
 *                                   input; PROGRESS, ETA, MACOS, NVRAM, DONE or ERROR back
 *
 * Nothing touches a disk until the person clicks "Erase and Install" (or "Install", for
 * the free space beside Mac OS X) in the sheet that says exactly what will happen; only
 * then is CONFIRM sent, and g4-install refuses without it. No account is made here: the
 * Setup Assistant asks for it when the Mac first starts.
 *
 *   g4-installer
 *   G4_INSTALL_BACKEND=PROGRAM      a stand-in for g4-install, run without sudo (the tests)
 *   G4_SETUP_DATA=DIR               G4 Linux's files from DIR (the tests)
 */
#include "setup-ui.h"

#include <gdk/gdkx.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>
#include <unistd.h>

#define BACKEND "/usr/sbin/g4-install"
#define TAIL_SECONDS 150        /* after the copy: the account's settings, GRUB, finishing */

enum { P_INTRO, P_LICENCE, P_DEST, P_MACOS, P_READY, P_INSTALL, P_DONE, P_FAILED, N_PAGES };
static const char *PAGE_ID[N_PAGES] = {"intro", "licence", "dest", "macos", "ready", "install", "done", "failed"};
static const int PAGE_STEP[N_PAGES] = {0, 1, 2, 2, 3, 3, 4, 4};
static const char *STEPS[] = {"Introduction", "Licence", "Destination", "Installation", "Summary"};
#define N_STEPS 5

typedef struct {
	char *part, *kind, *name, *volume;
} MacOs;

typedef struct {
	char *dev, *model, *label, *tran;
	char *g4linux;          /* a G4 Linux on it already: its version (erased with it) */
	guint64 bytes;
	int free_mib;
	GPtrArray *macos;
} Disk;

static GtkWidget *win, *stack, *step_dot[N_STEPS], *step_label[N_STEPS], *back_btn, *go_btn, *extra_btn;
static int page = P_INTRO, step_now;
static gboolean installing, probed, probe_failed;
static char *probe_error;

/* What --probe said */
static GPtrArray *disks;
static char *power = NULL, *system_name = NULL;
static int need_mib = 8192;

/* The person's choices */
static Disk *chosen;
static gboolean use_free;       /* the free space beside Mac OS X, else the whole disk */

/* Pages' moving parts */
static GtkWidget *intro_power, *dest_flow, *dest_info, *dest_free_radio, *dest_erase_radio, *dest_options, *dest_warn,
	*dest_warn_label, *dest_free_note, *dest_wait, *macos_text, *ready_text, *ready_warn, *inst_bar, *inst_status,
	*inst_remaining, *done_text, *fail_text;

/* The install's progress */
static int pct;
static double copy_eta = -1, shown_eta = -1;
static gint64 step_started;
static char *macos_after, *nvram_note;

static void show_page(int p);
static void on_go(GtkButton *b, gpointer u);

static void destroy_child(GtkWidget *w, gpointer u)
{
	(void)u;
	gtk_widget_destroy(w);
}

/* ---- Disks: what to call them ---- */

static const MacOs *disk_macosx(const Disk *d)
{
	for (guint i = 0; d->macos && i < d->macos->len; i++) {
		const MacOs *m = g_ptr_array_index(d->macos, i);
		if (!strcmp(m->kind, "macosx"))
			return m;
	}
	return d->macos && d->macos->len ? g_ptr_array_index(d->macos, 0) : NULL;
}

/* "Hitachi HTS541080G9AT00 (80 GB)" -> "Hitachi (80 GB)"-ish: the model's first words. */
static char *disk_name(const Disk *d)
{
	const MacOs *m = disk_macosx(d);
	if (m && m->volume && *m->volume)
		return g_strdup(m->volume);
	g_autofree char *model = g_strstrip(g_strdup(d->model && *d->model && strcmp(d->model, "disk") ? d->model : "Disk"));
	if (g_utf8_strlen(model, -1) > 26) {
		char *sp = strchr(model, ' ');
		if (sp && sp - model >= 3)
			*sp = 0;
		else
			model[24] = 0;
	}
	return g_strdup(model);
}

/* What the disk has that erasing it would take: "Mac OS X 10.5.8 (Leopard) and G4 Linux 2026.12.5" */
static char *disk_contents(const Disk *d)
{
	const MacOs *m = disk_macosx(d);
	if (m && d->g4linux)
		return g_strdup_printf("%s and %s", m->name, d->g4linux);
	return g_strdup(m ? m->name : d->g4linux);
}

static gboolean disk_big_enough(const Disk *d) { return d->bytes / 1048576 >= (guint64)need_mib + 16; }
static gboolean disk_has_free(const Disk *d) { return !strcmp(d->label, "mac") && d->free_mib >= need_mib; }
static gboolean disk_blank(const Disk *d) { return !strcmp(d->label, "none") || !strcmp(d->label, "unknown") || !*d->label; }

/* ---- Talking to g4-install ---- */

static char **backend_argv(const char *mode)
{
	const char *fake = g_getenv("G4_INSTALL_BACKEND");
	if (fake && *fake)
		return g_strdupv((char *[]){(char *)fake, (char *)mode, NULL});
	if (getuid() == 0)
		return g_strdupv((char *[]){BACKEND, (char *)mode, NULL});
	return g_strdupv((char *[]){"sudo", "-n", BACKEND, (char *)mode, NULL});
}

static void disk_free(Disk *d)
{
	g_free(d->dev), g_free(d->model), g_free(d->label), g_free(d->tran), g_free(d->g4linux);
	if (d->macos)
		g_ptr_array_unref(d->macos);
	g_free(d);
}

static void macos_free(MacOs *m)
{
	g_free(m->part), g_free(m->kind), g_free(m->name), g_free(m->volume);
	g_free(m);
}

static void parse_probe(const char *out)
{
	disks = g_ptr_array_new_with_free_func((GDestroyNotify)disk_free);
	g_auto(GStrv) lines = g_strsplit(out, "\n", -1);
	gboolean ended = FALSE;
	for (char **l = lines; *l; l++) {
		g_auto(GStrv) f = g_strsplit(*l, "\t", -1);
		guint n = g_strv_length(f);
		if (n >= 2 && !strcmp(f[0], "power"))
			g_free(power), power = g_strdup(f[1]);
		else if (n >= 2 && !strcmp(f[0], "need"))
			need_mib = MAX(atoi(f[1]), 1024);
		else if (n >= 2 && !strcmp(f[0], "system"))
			g_free(system_name), system_name = g_strdup(f[1]);
		else if (n >= 7 && !strcmp(f[0], "disk")) {
			Disk *d = g_new0(Disk, 1);
			d->dev = g_strdup(f[1]);
			d->bytes = g_ascii_strtoull(f[2], NULL, 10);
			d->model = g_strdup(f[3]);
			d->label = g_strdup(f[4]);
			d->free_mib = atoi(f[5]);
			d->tran = g_strdup(f[6]);
			d->macos = g_ptr_array_new_with_free_func((GDestroyNotify)macos_free);
			g_ptr_array_add(disks, d);
		} else if (n >= 5 && !strcmp(f[0], "macos")) {
			for (guint i = 0; i < disks->len; i++) {
				Disk *d = g_ptr_array_index(disks, i);
				if (strcmp(d->dev, f[1]))
					continue;
				MacOs *m = g_new0(MacOs, 1);
				m->part = g_strdup(f[2]);
				m->kind = g_strdup(f[3]);
				m->name = g_strdup(f[4]);
				m->volume = g_strdup(n >= 6 ? f[5] : "");
				g_ptr_array_add(d->macos, m);
			}
		} else if (n >= 4 && !strcmp(f[0], "g4linux")) {
			for (guint i = 0; i < disks->len; i++) {
				Disk *d = g_ptr_array_index(disks, i);
				if (!strcmp(d->dev, f[1]) && !d->g4linux)
					d->g4linux = g_strdup_printf("G4 Linux %s", f[3]);
			}
		} else if (n >= 1 && !strcmp(f[0], "end"))
			ended = TRUE;
	}
	if (!ended) {
		probe_failed = TRUE;
		g_free(probe_error);
		probe_error = g_strdup("The installer couldn't look at this Mac's disks.");
	}
}

static void fill_disks(void);

static void on_probed(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autofree char *out = NULL, *err = NULL;
	g_autoptr(GError) e = NULL;
	if (!g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, &err, &e) ||
	    !g_subprocess_get_successful(G_SUBPROCESS(src))) {
		probe_failed = TRUE;
		probe_error = g_strdup_printf("The installer couldn't look at this Mac's disks%s%s", err && *err ? ": " : ".",
					      err && *err ? g_strstrip(err) : "");
		g_printerr("g4-installer: --probe failed: %s\n", e ? e->message : err ? err : "");
	}
	if (out)
		parse_probe(out);
	probed = TRUE;
	if (intro_power)
		gtk_widget_set_visible(intro_power, !g_strcmp0(power, "no"));
	fill_disks();
	if (page == P_DEST)
		show_page(P_DEST);
}

static void probe(void)
{
	g_auto(GStrv) argv = backend_argv("--probe");
	g_autoptr(GError) e = NULL;
	GSubprocess *p = g_subprocess_newv((const char *const *)argv,
					   G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e);
	if (!p) {
		probe_failed = probed = TRUE;
		probe_error = g_strdup_printf("The installer couldn't start: %s", e->message);
		return;
	}
	g_subprocess_communicate_utf8_async(p, NULL, NULL, on_probed, NULL);
	g_object_unref(p);
}

/* ---- The install ---- */

static double remaining(void)
{
	double now = g_get_monotonic_time() / 1e6;
	if (pct < 10)
		return -1;
	if (pct < 80)
		return copy_eta < 0 ? -1 : copy_eta + TAIL_SECONDS;
	double left = pct < 92 ? 120 : pct < 98 ? 60 : 20;
	return MAX(left - (now - step_started / 1e6), 10);
}

static void show_remaining(void)
{
	double r = remaining();
	if (r >= 0)
		shown_eta = shown_eta < 0 ? r : shown_eta * .7 + r * .3;
	g_autofree char *s = sui_remaining(r < 0 ? -1 : shown_eta);
	gtk_label_set_text(GTK_LABEL(inst_remaining), s);
}

/* The screen kept awake while it installs (half an hour from a CD, and someone may be
 * watching): the idle watcher (apps/lock/idle.c) hears XResetScreenSaver, as a film's. */
static void keep_awake(void)
{
	GdkDisplay *d = gdk_display_get_default();
	if (GDK_IS_X11_DISPLAY(d))
		XResetScreenSaver(GDK_DISPLAY_XDISPLAY(d));
}

static gboolean tick_remaining(gpointer u)
{
	(void)u;
	if (!installing)
		return G_SOURCE_REMOVE;
	show_remaining();
	keep_awake();
	return G_SOURCE_CONTINUE;
}

static void install_line(const char *line)
{
	if (g_str_has_prefix(line, "PROGRESS ")) {
		char *end;
		int p = (int)strtol(line + 9, &end, 10);
		if (p != pct)
			step_started = g_get_monotonic_time();
		pct = CLAMP(p, 0, 100);
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(inst_bar), pct / 100.0);
		gtk_label_set_text(GTK_LABEL(inst_status), g_strstrip(end));
		show_remaining();
	} else if (g_str_has_prefix(line, "ETA ")) {
		/* (rsync's first guesses, before it knows its speed, are left out) */
		if (pct >= 12 && atof(line + 4) > 0) {
			copy_eta = atof(line + 4);
			show_remaining();
		}
	} else if (g_str_has_prefix(line, "MACOS ")) {
		g_free(macos_after), macos_after = g_strdup(line + 6);
	} else if (g_str_has_prefix(line, "NVRAM ")) {
		g_free(nvram_note), nvram_note = g_strdup(line + 6);
	} else if (!strcmp(line, "DONE")) {
		installing = FALSE;
		show_page(P_DONE);
	} else if (g_str_has_prefix(line, "ERROR ")) {
		installing = FALSE;
		gtk_label_set_text(GTK_LABEL(fail_text), line + 6);
		show_page(P_FAILED);
	} else if (*line) {
		g_printerr("g4-install: %s\n", line);
	}
}

static void read_next(GDataInputStream *in);

static void on_line(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	GDataInputStream *in = G_DATA_INPUT_STREAM(src);
	g_autoptr(GError) e = NULL;
	g_autofree char *line = g_data_input_stream_read_line_finish_utf8(in, res, NULL, &e);
	if (!line) {
		/* Its end: without DONE or ERROR, it stopped by itself. */
		if (installing) {
			installing = FALSE;
			gtk_label_set_text(GTK_LABEL(fail_text), "The installer stopped before it had finished.");
			show_page(P_FAILED);
		}
		g_object_unref(in);
		return;
	}
	install_line(line);
	read_next(in);
}

static void read_next(GDataInputStream *in)
{
	g_data_input_stream_read_line_async(in, G_PRIORITY_DEFAULT, NULL, on_line, NULL);
}

/* The person agreed (in the sheet): only now is the disk named to g4-install with CONFIRM. */
static void install_start(void)
{
	const char *layout = use_free ? "free" : "erase";
	g_autoptr(GString) a = g_string_new(NULL);
	g_string_append_printf(a, "DISK=%s\nLAYOUT=%s\nCONFIRM=%s %s\n", chosen->dev, layout, layout, chosen->dev);
	g_auto(GStrv) argv = backend_argv("--answers");
	g_autoptr(GError) e = NULL;
	GSubprocess *p = g_subprocess_newv((const char *const *)argv,
					   G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
						   G_SUBPROCESS_FLAGS_STDERR_MERGE, &e);
	if (!p) {
		gtk_label_set_text(GTK_LABEL(fail_text), e->message);
		show_page(P_FAILED);
		return;
	}
	installing = TRUE;
	pct = 0;
	copy_eta = shown_eta = -1;
	step_started = g_get_monotonic_time();
	show_page(P_INSTALL);
	GOutputStream *to = g_subprocess_get_stdin_pipe(p);
	g_output_stream_write_all(to, a->str, a->len, NULL, NULL, NULL);
	g_output_stream_close(to, NULL, NULL);
	GDataInputStream *in = g_data_input_stream_new(g_subprocess_get_stdout_pipe(p));
	read_next(in);
	g_timeout_add_seconds(5, tick_remaining, NULL);
	g_object_unref(p);
}

/* ---- The sheet: exactly what will happen, and the one button that does it ---- */

static void ask_to_install(void)
{
	g_autofree char *name = disk_name(chosen), *size = sui_size(chosen->bytes), *contents = disk_contents(chosen);
	const MacOs *m = disk_macosx(chosen);
	g_autofree char *title = NULL, *detail = NULL;
	const char *yes;
	if (use_free) {
		title = g_strdup_printf("Install G4 Linux in the free space on “%s”?", name);
		detail = g_strdup_printf("%s and everything else on this disk stay as they are.", m ? m->name : "What's on the disk");
		yes = "Install";
	} else {
		title = g_strdup_printf("Erase “%s” and install G4 Linux?", name);
		detail = contents ? g_strdup_printf("Everything on this %s disk will be erased, including %s. This can't be undone.", size, contents)
			   : disk_blank(chosen) ? g_strdup_printf("This %s disk is empty. It will be formatted for G4 Linux.", size)
						: g_strdup_printf("Everything on this %s disk will be erased. This can't be undone.", size);
		yes = "Erase and Install";
	}
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(win), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      use_free ? GTK_MESSAGE_QUESTION : GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", title);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
	gtk_window_set_title(GTK_WINDOW(d), "Install G4 Linux");
	GtkWidget *no = gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL);
	GtkWidget *b = gtk_dialog_add_button(GTK_DIALOG(d), yes, GTK_RESPONSE_ACCEPT);
	sui_class(b, use_free ? "suggested-action" : "destructive-action");
	/* The buttons at the right, each its own width, as the Mac's sheets have them. */
	GtkWidget *bb = gtk_widget_get_parent(b);
	if (GTK_IS_BUTTON_BOX(bb)) {
		gtk_button_box_set_layout(GTK_BUTTON_BOX(bb), GTK_BUTTONBOX_END);
		gtk_box_set_spacing(GTK_BOX(bb), 8);
		gtk_button_box_set_child_non_homogeneous(GTK_BUTTON_BOX(bb), no, TRUE);
		gtk_button_box_set_child_non_homogeneous(GTK_BUTTON_BOX(bb), b, TRUE);
		gtk_widget_set_hexpand(no, FALSE);
		gtk_widget_set_hexpand(b, FALSE);
		sui_class(bb, "gs-buttons");
	}
	/* Erasing: Return cancels, so going ahead is always a deliberate click (or Tab, then
	 * Return) on "Erase and Install". The free space: Return installs. */
	gtk_dialog_set_default_response(GTK_DIALOG(d), use_free ? GTK_RESPONSE_ACCEPT : GTK_RESPONSE_CANCEL);
	gtk_widget_grab_focus(use_free ? b : no);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	if (r == GTK_RESPONSE_ACCEPT)
		install_start();
}

/* ---- The steps down the left ---- */

static gboolean on_dot_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	int i = GPOINTER_TO_INT(u);
	double x = gtk_widget_get_allocated_width(w) / 2.0, y = gtk_widget_get_allocated_height(w) / 2.0;
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	GdkRGBA accent = {0, .48, 1, 1}, grey = {.6, .6, .63, 1};
	gtk_style_context_lookup_color(sc, "g4_accent", &accent);
	gtk_style_context_lookup_color(sc, "g4_text_tertiary", &grey);
	cairo_arc(cr, x, y, 4.5, 0, 2 * G_PI);
	if (i == step_now) {
		gdk_cairo_set_source_rgba(cr, &accent);
		cairo_fill(cr);
	} else if (i < step_now) {
		gdk_cairo_set_source_rgba(cr, &grey);
		cairo_fill(cr);
	} else {
		gdk_cairo_set_source_rgba(cr, &grey);
		cairo_set_line_width(cr, 1.2);
		cairo_arc(cr, x, y, 4, 0, 2 * G_PI);
		cairo_new_path(cr);
		cairo_arc(cr, x, y, 4, 0, 2 * G_PI);
		cairo_stroke(cr);
	}
	return TRUE;
}

static void steps_update(void)
{
	for (int i = 0; i < N_STEPS; i++) {
		GtkStyleContext *sc = gtk_widget_get_style_context(step_label[i]);
		gtk_style_context_remove_class(sc, "gi-current");
		gtk_style_context_remove_class(sc, "gi-past");
		if (i == step_now)
			gtk_style_context_add_class(sc, "gi-current");
		else if (i < step_now)
			gtk_style_context_add_class(sc, "gi-past");
		gtk_widget_queue_draw(step_dot[i]);
	}
}

/* The faint G4 under the steps, as the Mac's installers have their mark. */
static gboolean on_sidebar_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	static GdkPixbuf *logo;
	if (!logo)
		logo = sui_logo(150);
	int h = gtk_widget_get_allocated_height(w), wd = gtk_widget_get_allocated_width(w);
	if (logo) {
		double lw = gdk_pixbuf_get_width(logo), lh = gdk_pixbuf_get_height(logo);
		gdk_cairo_set_source_pixbuf(cr, logo, (wd - lw) / 2, h - lh - 34);
		cairo_paint_with_alpha(cr, .16);
	}
	return FALSE;
}

/* ---- The pages ---- */

static GtkWidget *page_box(const char *title)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	GtkWidget *t = sui_label(title, "gs-title-small", 0, 50);
	gtk_box_pack_start(GTK_BOX(box), t, FALSE, FALSE, 0);
	GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_widget_set_margin_bottom(sep, 4);
	gtk_box_pack_start(GTK_BOX(box), sep, FALSE, FALSE, 0);
	return box;
}

static GtkWidget *notice(const char *cls, const char *icon, GtkWidget **label)
{
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	sui_class(b, cls);
	GtkWidget *i = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_LARGE_TOOLBAR);
	gtk_widget_set_valign(i, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(b), i, FALSE, FALSE, 0);
	*label = sui_label("", "gs-body", 0, 60);
	gtk_box_pack_start(GTK_BOX(b), *label, TRUE, TRUE, 0);
	return b;
}

static GtkWidget *build_intro(void)
{
	const Machine *m = sui_machine();
	GtkWidget *box = page_box("Welcome to G4 Linux");
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 22);
	gtk_widget_set_margin_top(row, 10);
	g_autoptr(GdkPixbuf) pic = sui_machine_picture(128);
	GtkWidget *img = gtk_image_new_from_pixbuf(pic);
	gtk_widget_set_valign(img, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(row), img, FALSE, FALSE, 0);
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	g_autofree char *who = *m->detail ? g_strdup_printf("%s, %s", m->name, m->detail) : g_strdup(m->name);
	g_autofree char *lead = g_markup_printf_escaped(
		"You'll be guided through the steps to install <b>%s</b> on this %s.",
		system_name ? system_name : "G4 Linux 27 Tasman", m->kind);
	gtk_box_pack_start(GTK_BOX(col), sui_markup(lead, "gs-big", 0, 44), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), sui_label(who, "gs-note", 0, 54), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col),
			   sui_label("G4 Linux is made for G4 Macs alone, from the kernel to the Dock. Installing takes a "
				     "while from a CD: you'll choose a disk, then the installer does the rest. Nothing is "
				     "changed until you agree to it.",
				     "gs-body", 0, 54), FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(col),
			   sui_label("When it restarts, the Setup Assistant helps you choose your region and keyboard, join "
				     "Wi-Fi and make your account.", "gs-body", 0, 54), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
	GtkWidget *l;
	intro_power = notice("gs-warning", "battery-caution", &l);
	g_autofree char *pw = g_strdup_printf("This %s is running on its battery. Connect the power adapter before you "
					      "install: if it ran out part of the way, the disk would be left half-written.", m->kind);
	gtk_label_set_text(GTK_LABEL(l), pw);
	sui_hideable(intro_power);
	gtk_widget_set_visible(intro_power, !g_strcmp0(power, "no"));
	gtk_box_pack_end(GTK_BOX(box), intro_power, FALSE, FALSE, 0);
	return box;
}

static const char CREDITS[] =
	"G4 Linux 27 Tasman\n"
	"Orchestrated by Dylan Davies with Claude, in Aotearoa New Zealand.\n\n"
	"G4 Linux is free software. Its own programs (the installer, the desktop and its apps, Software "
	"Update) are yours to use, study, share and change under the GNU General Public License, version 2 "
	"or (at your option) any later version. Its patches to the Linux kernel are under version 2 only, as "
	"the kernel is. Its artwork is under Creative Commons Attribution-ShareAlike 4.0. The GPL's own words "
	"follow below.\n\n"
	"G4 Linux stands on the work of thousands of people, and thanks them:\n"
	"  •  Linux, and Gentoo, from which G4 Linux is built\n"
	"  •  GNU, X.Org, Mesa, GTK, GLib, cairo and Pango\n"
	"  •  WebKitGTK, GStreamer, mpv, SQLite, OpenSSL, curl, MuPDF and libarchive\n"
	"  •  WhiteSur, the icons by Vince Liu (GPL-3.0)\n"
	"  •  Inter, the typeface by Rasmus Andersson (SIL Open Font License)\n"
	"  •  The Tasman photographs, each credited by place and photographer in Desktop & Dock\n"
	"  •  The welcome's music, made for G4 Linux with ElevenLabs\n"
	"Every program keeps its own licence: each package's is named in /var/db/pkg (its LICENSE file).\n\n"
	"The AirPort Extreme's firmware is Broadcom's and isn't open source: G4 Linux carries it so Wi-Fi "
	"works from the first start, as other distributions do.\n\n"
	"G4 Linux comes with no warranty, to the extent the law allows (sections 11 and 12 below).\n\n"
	"Mac, PowerBook, iBook and AltiVec are trademarks of their respective owners.\n\n"
	"────────────────────────────────────────\n\n";

static GtkWidget *build_licence(void)
{
	GtkWidget *box = page_box("Licence");
	gtk_box_pack_start(GTK_BOX(box), sui_label("G4 Linux is free software, and it stands on others' work. Here's how "
						   "you may use it, and who made it possible.", "gs-body", 0, 64),
			   FALSE, FALSE, 0);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	sui_class(sw, "gs-box");
	GtkWidget *tv = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tv), FALSE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 14);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tv), 14);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 12);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(tv), 12);
	GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
	GtkTextTag *bold = gtk_text_buffer_create_tag(buf, "b", "weight", PANGO_WEIGHT_SEMIBOLD, "scale", 1.15, NULL);
	GtkTextTag *mono = gtk_text_buffer_create_tag(buf, "m", "family", "monospace", "scale", .9, NULL);
	GtkTextIter it;
	gtk_text_buffer_get_start_iter(buf, &it);
	const char *nl = strchr(CREDITS, '\n');
	gtk_text_buffer_insert_with_tags(buf, &it, CREDITS, (int)(nl - CREDITS), bold, NULL);
	gtk_text_buffer_insert(buf, &it, nl, -1);
	g_autofree char *gpl_file = sui_data("setup/COPYING"), *gpl = NULL;
	if (g_file_get_contents(gpl_file, &gpl, NULL, NULL) && g_utf8_validate(gpl, -1, NULL))
		gtk_text_buffer_insert_with_tags(buf, &it, gpl, -1, mono, NULL);
	else
		gtk_text_buffer_insert(buf, &it, "The GNU General Public License, version 2: https://www.gnu.org/licenses/old-licenses/gpl-2.0.html", -1);
	gtk_container_add(GTK_CONTAINER(sw), tv);
	gtk_box_pack_start(GTK_BOX(box), sw, TRUE, TRUE, 0);
	return box;
}

/* A disk's tile: its picture, name, size, and what's on it. */
static GtkWidget *disk_tile(Disk *d)
{
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	gtk_widget_set_size_request(b, 132, -1);
	gboolean usb = !g_strcmp0(d->tran, "usb");
	gtk_box_pack_start(GTK_BOX(b), sui_drive(64, usb), FALSE, FALSE, 2);
	g_autofree char *name = disk_name(d), *size = sui_size(d->bytes);
	GtkWidget *n = sui_label(name, "gs-body", .5, 16);
	gtk_label_set_ellipsize(GTK_LABEL(n), PANGO_ELLIPSIZE_END);
	gtk_label_set_lines(GTK_LABEL(n), 2);
	gtk_box_pack_start(GTK_BOX(b), n, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), sui_label(size, "gs-note", .5, 0), FALSE, FALSE, 0);
	const MacOs *m = disk_macosx(d);
	const char *what = m ? m->name : d->g4linux ? d->g4linux : disk_blank(d) ? "Empty" : NULL;
	if (!disk_big_enough(d))
		what = "Too small";
	if (what) {
		GtkWidget *w = sui_label(what, "gs-small", .5, 18);
		gtk_box_pack_start(GTK_BOX(b), w, FALSE, FALSE, 0);
	}
	gtk_widget_set_sensitive(b, disk_big_enough(d));
	g_object_set_data(G_OBJECT(b), "disk", d);
	return b;
}

static void dest_update(void)
{
	gboolean ok = chosen && disk_big_enough(chosen);
	/* Continue is the disk's to allow only on Destination: the disks can come (the probe
	 * end) while another page is up, slowly from a CD, and must leave its Continue be. */
	if (page == P_DEST)
		gtk_widget_set_sensitive(go_btn, ok);
	if (!chosen) {
		gtk_label_set_text(GTK_LABEL(dest_info), disks && disks->len ? "Choose a disk." : "");
		gtk_widget_hide(dest_options);
		gtk_widget_hide(dest_warn);
		return;
	}
	g_autofree char *name = disk_name(chosen), *size = sui_size(chosen->bytes);
	const MacOs *m = disk_macosx(chosen);
	gboolean has_free = disk_has_free(chosen);
	g_autofree char *free_size = sui_size((guint64)chosen->free_mib * 1048576), *contents = disk_contents(chosen);
	g_autofree char *info = NULL;
	if (!disk_big_enough(chosen))
		info = g_strdup_printf("“%s” is too small: G4 Linux needs at least %d GB.", name, (need_mib + 1023) / 1024);
	else if (contents && has_free)
		info = g_strdup_printf("“%s” (%s) has %s on it, and %s free.", name, size, contents, free_size);
	else if (contents)
		info = g_strdup_printf("“%s” (%s) has %s on it.", name, size, contents);
	else if (disk_blank(chosen))
		info = g_strdup_printf("“%s” (%s) is empty.", name, size);
	else
		info = g_strdup_printf("“%s” (%s).", name, size);
	gtk_label_set_text(GTK_LABEL(dest_info), info);

	/* The free space beside Mac OS X: offered when there's room, explained when there isn't. */
	gboolean offer = !strcmp(chosen->label, "mac") && (m || has_free);
	gtk_widget_set_visible(dest_options, offer && disk_big_enough(chosen));
	if (offer) {
		g_autofree char *lf = !has_free && m ? g_strdup_printf("Install beside %s", m->name)
				      : m ? g_strdup_printf("Install beside %s, in the free space (%s)", m->name, free_size)
					  : g_strdup_printf("Install in the free space (%s)", free_size);
		gtk_button_set_label(GTK_BUTTON(dest_free_radio), lf);
		gtk_widget_set_sensitive(dest_free_radio, has_free);
		gtk_widget_set_visible(dest_free_note, !has_free);
		if (!has_free) {
			g_autofree char *why = g_strdup_printf(
				"To keep %s, first make at least %d GB of room: in Mac OS X, open Disk Utility, choose the "
				"disk, then Partition, and make its partition smaller. Then start the installer again.",
				m ? m->name : "what's there", (need_mib + 1023) / 1024);
			gtk_label_set_text(GTK_LABEL(dest_free_note), why);
			use_free = FALSE;
		}
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(use_free ? dest_free_radio : dest_erase_radio), TRUE);
	} else {
		use_free = FALSE;
	}

	/* What erasing costs, in red, whenever it's what will happen. */
	gboolean erase = !use_free && disk_big_enough(chosen);
	gtk_widget_set_visible(dest_warn, erase && !disk_blank(chosen));
	if (erase) {
		g_autofree char *w = contents ? g_strdup_printf("Everything on “%s” will be erased, including %s.", name, contents)
					      : g_strdup_printf("Everything on “%s” will be erased.", name);
		gtk_label_set_text(GTK_LABEL(dest_warn_label), w);
	}
}

static void on_disk_selected(GtkFlowBox *f, gpointer u)
{
	(void)u;
	GList *sel = gtk_flow_box_get_selected_children(f);
	chosen = sel ? g_object_get_data(G_OBJECT(gtk_bin_get_child(GTK_BIN(sel->data))), "disk") : NULL;
	g_list_free(sel);
	/* A disk with Mac OS X and room beside it: keeping Mac OS X comes first. */
	use_free = chosen && disk_has_free(chosen);
	dest_update();
}

static void on_layout(GtkToggleButton *b, gpointer u)
{
	(void)u;
	if (!gtk_toggle_button_get_active(b))
		return;
	use_free = GTK_WIDGET(b) == dest_free_radio;
	dest_update();
}

static void fill_disks(void)
{
	if (!dest_flow)
		return;
	gtk_container_foreach(GTK_CONTAINER(dest_flow), destroy_child, NULL);
	chosen = NULL;
	gtk_widget_set_visible(dest_wait, !probed || probe_failed || !disks || !disks->len);
	if (!probed)
		return;
	if (probe_failed || !disks || !disks->len) {
		gtk_label_set_text(GTK_LABEL(dest_wait), probe_failed ? probe_error : "No disk was found to install to. "
				   "Check that the Mac's own drive is connected, then start the installer again.");
		dest_update();
		return;
	}
	GtkFlowBoxChild *first = NULL;
	/* As many to a line as there are disks (at most 4), from the left: a flow box asks for a
	 * full line's width however few it holds, and the window would grow as the disks come. */
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(dest_flow), MIN(disks->len, 4));
	gtk_widget_set_halign(dest_flow, GTK_ALIGN_START);
	for (guint i = 0; i < disks->len; i++) {
		Disk *d = g_ptr_array_index(disks, i);
		GtkWidget *t = disk_tile(d);
		gtk_flow_box_insert(GTK_FLOW_BOX(dest_flow), t, -1);
		GtkFlowBoxChild *c = GTK_FLOW_BOX_CHILD(gtk_widget_get_parent(t));
		gtk_widget_set_sensitive(GTK_WIDGET(c), disk_big_enough(d));
		/* the Mac's own disk first: the first big enough, and not a USB stick if there's another */
		if (disk_big_enough(d) && (!first || (!g_strcmp0(((Disk *)g_object_get_data(G_OBJECT(gtk_bin_get_child(GTK_BIN(first))), "disk"))->tran, "usb") &&
						     g_strcmp0(d->tran, "usb"))))
			first = c;
	}
	gtk_widget_show_all(dest_flow);
	if (first) {
		gtk_flow_box_select_child(GTK_FLOW_BOX(dest_flow), first);
		on_disk_selected(GTK_FLOW_BOX(dest_flow), NULL);
	} else {
		dest_update();
	}
}

static GtkWidget *build_dest(void)
{
	GtkWidget *box = page_box("Select a Destination");
	gtk_box_pack_start(GTK_BOX(box), sui_label("Select the disk where you want to install G4 Linux.", "gs-body", 0, 64),
			   FALSE, FALSE, 0);
	GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	sui_class(frame, "gs-box");
	gtk_widget_set_size_request(frame, -1, 150);
	dest_flow = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(dest_flow), GTK_SELECTION_SINGLE);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(dest_flow), TRUE);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(dest_flow), 4);
	gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(dest_flow), FALSE);
	gtk_widget_set_halign(dest_flow, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(dest_flow, GTK_ALIGN_CENTER);
	gtk_container_set_border_width(GTK_CONTAINER(dest_flow), 10);
	g_signal_connect(dest_flow, "selected-children-changed", G_CALLBACK(on_disk_selected), NULL);
	/* Return (or a double-click) on a disk: Continue */
	g_signal_connect_swapped(dest_flow, "child-activated", G_CALLBACK(on_go), NULL);
	dest_wait = sui_label("Looking at this Mac's disks…", "gs-note", .5, 56);
	gtk_widget_set_vexpand(dest_wait, TRUE);
	gtk_box_pack_start(GTK_BOX(frame), dest_wait, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(frame), dest_flow, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), frame, FALSE, FALSE, 0);

	dest_info = sui_label("", "gs-body", 0, 70);
	gtk_box_pack_start(GTK_BOX(box), dest_info, FALSE, FALSE, 0);
	dest_options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	dest_free_radio = gtk_radio_button_new_with_label(NULL, "Install in the free space");
	dest_free_note = sui_label("", "gs-note", 0, 66);
	gtk_widget_set_margin_start(dest_free_note, 26);
	dest_erase_radio = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(dest_free_radio), "Erase the whole disk and install G4 Linux");
	g_signal_connect(dest_free_radio, "toggled", G_CALLBACK(on_layout), NULL);
	g_signal_connect(dest_erase_radio, "toggled", G_CALLBACK(on_layout), NULL);
	gtk_box_pack_start(GTK_BOX(dest_options), dest_free_radio, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(dest_options), dest_free_note, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(dest_options), dest_erase_radio, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(dest_free_note, TRUE);
	gtk_widget_show(dest_free_radio);
	gtk_widget_show(dest_erase_radio);
	gtk_widget_set_no_show_all(dest_options, TRUE);
	gtk_box_pack_start(GTK_BOX(box), dest_options, FALSE, FALSE, 0);
	dest_warn = notice("gs-danger", "dialog-warning", &dest_warn_label);
	sui_hideable(dest_warn);
	gtk_box_pack_end(GTK_BOX(box), dest_warn, FALSE, FALSE, 0);
	return box;
}

/* The key: a keyboard's X, as on the Mac's own. */
static gboolean on_key_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	const char *cap = u;
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	double s = MIN(W, H) - 12, x = (W - s) / 2, y = (H - s) / 2;
	sui_rounded(cr, x + 1, y + 4, s, s, s * .14);
	cairo_set_source_rgba(cr, 0, 0, 0, .22);
	cairo_fill(cr);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, y, 0, y + s);
	cairo_pattern_add_color_stop_rgb(g, 0, .99, .99, 1);
	cairo_pattern_add_color_stop_rgb(g, 1, .86, .87, .89);
	sui_rounded(cr, x, y, s, s, s * .14);
	cairo_set_source(cr, g);
	cairo_fill_preserve(cr);
	cairo_pattern_destroy(g);
	cairo_set_source_rgba(cr, 0, 0, 0, .25);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	PangoLayout *l = gtk_widget_create_pango_layout(w, cap);
	g_autofree char *font = g_strdup_printf("Inter Medium %dpx", (int)(s * (strlen(cap) > 1 ? .22 : .42)));
	PangoFontDescription *fd = pango_font_description_from_string(font);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	int tw, th;
	pango_layout_get_pixel_size(l, &tw, &th);
	cairo_set_source_rgb(cr, .2, .2, .22);
	cairo_move_to(cr, x + (s - tw) / 2, y + (s - th) / 2);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return TRUE;
}

static GtkWidget *build_macos(void)
{
	GtkWidget *box = page_box("Mac OS X Stays One Key Away");
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 26);
	gtk_widget_set_margin_top(row, 18);
	GtkWidget *keys = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	GtkWidget *x = gtk_drawing_area_new(), *opt = gtk_drawing_area_new();
	gtk_widget_set_size_request(x, 120, 120);
	gtk_widget_set_size_request(opt, 120, 76);
	g_signal_connect(x, "draw", G_CALLBACK(on_key_draw), "X");
	g_signal_connect(opt, "draw", G_CALLBACK(on_key_draw), "option");
	gtk_box_pack_start(GTK_BOX(keys), x, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(keys), opt, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), keys, FALSE, FALSE, 0);
	macos_text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_box_pack_start(GTK_BOX(row), macos_text, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
	return box;
}

static void fill_macos(void)
{
	gtk_container_foreach(GTK_CONTAINER(macos_text), destroy_child, NULL);
	const MacOs *m = chosen ? disk_macosx(chosen) : NULL;
	const char *kind = sui_machine()->kind, *name = m ? m->name : "Mac OS X";
	g_autofree char *lead = g_markup_printf_escaped("<b>%s</b> stays on this %s, just as it is.", name, kind);
	gtk_box_pack_start(GTK_BOX(macos_text), sui_markup(lead, "gs-big", 0, 46), FALSE, FALSE, 0);
	g_autofree char *a = g_strdup_printf("G4 Linux becomes the %s's startup disk. To start %s instead, press X as the %s "
					     "starts up: a line at the top of the screen says when.", kind, name, kind);
	gtk_box_pack_start(GTK_BOX(macos_text), sui_label(a, "gs-body", 0, 50), FALSE, FALSE, 0);
	g_autofree char *b = g_strdup_printf("Or hold Option as the %s chimes, and choose the disk you want.", kind);
	gtk_box_pack_start(GTK_BOX(macos_text), sui_label(b, "gs-body", 0, 50), FALSE, FALSE, 0);
	for (guint i = 0; chosen && i < chosen->macos->len; i++) {
		const MacOs *o = g_ptr_array_index(chosen->macos, i);
		if (!strcmp(o->kind, "macos9")) {
			g_autofree char *c = g_strdup_printf("%s is there too: press 9 as the %s starts.", o->name, kind);
			gtk_box_pack_start(GTK_BOX(macos_text), sui_label(c, "gs-body", 0, 50), FALSE, FALSE, 0);
		}
	}
	gtk_box_pack_start(GTK_BOX(macos_text),
			   sui_label("Your files in Mac OS X stay where they are. G4 Linux can open them from Files.", "gs-note", 0, 54),
			   FALSE, FALSE, 6);
	gtk_widget_show_all(macos_text);
}

static GtkWidget *build_ready(void)
{
	GtkWidget *box = page_box("Ready to Install");
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 20);
	gtk_widget_set_margin_top(row, 16);
	GtkWidget *drive = sui_drive(96, FALSE);
	gtk_widget_set_valign(drive, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(row), drive, FALSE, FALSE, 0);
	ready_text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_box_pack_start(GTK_BOX(row), ready_text, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
	GtkWidget *l;
	ready_warn = notice("gs-warning", "battery-caution", &l);
	gtk_label_set_text(GTK_LABEL(l), "Connect the power adapter first: the installer mustn't be stopped half way.");
	sui_hideable(ready_warn);
	gtk_box_pack_end(GTK_BOX(box), ready_warn, FALSE, FALSE, 0);
	return box;
}

static void fill_ready(void)
{
	gtk_container_foreach(GTK_CONTAINER(ready_text), destroy_child, NULL);
	g_autofree char *name = disk_name(chosen), *size = sui_size(chosen->bytes), *contents = disk_contents(chosen);
	const MacOs *m = disk_macosx(chosen);
	const char *kind = sui_machine()->kind;
	g_autofree char *lead = g_markup_printf_escaped("<b>%s</b> will be installed on the disk “%s” (%s).",
							system_name ? system_name : "G4 Linux 27 Tasman", name, size);
	gtk_box_pack_start(GTK_BOX(ready_text), sui_markup(lead, "gs-big", 0, 44), FALSE, FALSE, 0);
	g_autofree char *how = use_free ? g_strdup_printf("It goes in the free space; %s stays as it is.", m ? m->name : "the rest of the disk")
					 : contents ? g_strdup_printf("The whole disk is erased first, %s with it.", contents)
					     : g_strdup("The whole disk is erased first.");
	gtk_box_pack_start(GTK_BOX(ready_text), sui_label(how, "gs-body", 0, 50), FALSE, FALSE, 0);
	g_autofree char *after = g_strdup_printf("Copying from the CD takes a while. When it's done, the %s restarts and the "
						 "Setup Assistant helps you make your account.", kind);
	gtk_box_pack_start(GTK_BOX(ready_text), sui_label(after, "gs-body", 0, 50), FALSE, FALSE, 0);
	gtk_widget_show_all(ready_text);
	gtk_widget_set_visible(ready_warn, !g_strcmp0(power, "no"));
}

static GtkWidget *build_install(void)
{
	GtkWidget *box = page_box("Installing G4 Linux");
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_set_valign(col, GTK_ALIGN_CENTER);
	gtk_widget_set_vexpand(col, TRUE);
	gtk_widget_set_margin_start(col, 30);
	gtk_widget_set_margin_end(col, 30);
	g_autoptr(GdkPixbuf) logo = sui_logo(96);
	gtk_box_pack_start(GTK_BOX(col), gtk_image_new_from_pixbuf(logo), FALSE, FALSE, 10);
	inst_status = sui_label("Starting…", "gs-body", 0, 60);
	gtk_label_set_ellipsize(GTK_LABEL(inst_status), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(col), inst_status, FALSE, FALSE, 0);
	inst_bar = gtk_progress_bar_new();
	sui_class(inst_bar, "gs-progress");
	gtk_box_pack_start(GTK_BOX(col), inst_bar, FALSE, FALSE, 0);
	inst_remaining = sui_label("Estimating time remaining…", "gs-note", 0, 60);
	gtk_box_pack_start(GTK_BOX(col), inst_remaining, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), col, TRUE, TRUE, 0);
	return box;
}

/* A green tick in a circle, or a red cross. */
static gboolean on_badge_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	gboolean ok = GPOINTER_TO_INT(u);
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w), r = MIN(W, H) / 2 - 4;
	cairo_arc(cr, W / 2, H / 2, r, 0, 2 * G_PI);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, H / 2 - r, 0, H / 2 + r);
	if (ok) {
		cairo_pattern_add_color_stop_rgb(g, 0, .40, .82, .36);
		cairo_pattern_add_color_stop_rgb(g, 1, .20, .64, .22);
	} else {
		cairo_pattern_add_color_stop_rgb(g, 0, .98, .40, .36);
		cairo_pattern_add_color_stop_rgb(g, 1, .82, .16, .14);
	}
	cairo_set_source(cr, g);
	cairo_fill(cr);
	cairo_pattern_destroy(g);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_set_line_width(cr, r * .18);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	double cx = W / 2, cy = H / 2;
	if (ok) {
		cairo_move_to(cr, cx - r * .42, cy + r * .02);
		cairo_line_to(cr, cx - r * .12, cy + r * .32);
		cairo_line_to(cr, cx + r * .44, cy - r * .30);
	} else {
		cairo_move_to(cr, cx - r * .32, cy - r * .32);
		cairo_line_to(cr, cx + r * .32, cy + r * .32);
		cairo_move_to(cr, cx + r * .32, cy - r * .32);
		cairo_line_to(cr, cx - r * .32, cy + r * .32);
	}
	cairo_stroke(cr);
	return TRUE;
}

static GtkWidget *result_page(const char *title, gboolean ok, GtkWidget **text)
{
	GtkWidget *box = page_box("Summary");
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_valign(col, GTK_ALIGN_CENTER);
	gtk_widget_set_vexpand(col, TRUE);
	GtkWidget *badge = gtk_drawing_area_new();
	gtk_widget_set_size_request(badge, 84, 84);
	g_signal_connect(badge, "draw", G_CALLBACK(on_badge_draw), GINT_TO_POINTER(ok));
	gtk_box_pack_start(GTK_BOX(col), badge, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), sui_label(title, "gs-title-small", .5, 50), FALSE, FALSE, 0);
	*text = ok ? gtk_box_new(GTK_ORIENTATION_VERTICAL, 8) : sui_label("", "gs-body", .5, 60);
	gtk_widget_set_halign(*text, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(col), *text, FALSE, FALSE, 0);
	if (!ok)
		gtk_box_pack_start(GTK_BOX(col), sui_label("The details are in /var/log/g4-install.log.", "gs-note", .5, 60), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), col, TRUE, TRUE, 0);
	return box;
}

static void fill_done(void)
{
	gtk_container_foreach(GTK_CONTAINER(done_text), destroy_child, NULL);
	const char *kind = sui_machine()->kind;
	g_autofree char *name = disk_name(chosen);
	g_autofree char *a = g_strdup_printf("G4 Linux is installed on “%s”. When the %s restarts, the Setup Assistant helps you "
					     "choose your region and make your account.", name, kind);
	gtk_box_pack_start(GTK_BOX(done_text), sui_label(a, "gs-body", .5, 58), FALSE, FALSE, 0);
	if (macos_after) {
		g_autofree char *b = g_strdup_printf("%s is still here: press X as the %s starts, or hold Option as it chimes.",
						     macos_after, kind);
		gtk_box_pack_start(GTK_BOX(done_text), sui_label(b, "gs-body", .5, 58), FALSE, FALSE, 0);
	}
	if (nvram_note)
		gtk_box_pack_start(GTK_BOX(done_text), sui_label(nvram_note, "gs-note", .5, 66), FALSE, FALSE, 0);
	g_autofree char *c = g_strdup_printf("Hold the %s button as the %s restarts, and the CD comes out.",
					     sui_machine_is_laptop() ? "trackpad" : "mouse", kind);
	gtk_box_pack_start(GTK_BOX(done_text), sui_label(c, "gs-note", .5, 58), FALSE, FALSE, 4);
	gtk_widget_show_all(done_text);
}

/* ---- Moving between pages ---- */

static void show_page(int p)
{
	page = p;
	step_now = PAGE_STEP[p];
	steps_update();
	if (p == P_MACOS)
		fill_macos();
	else if (p == P_READY)
		fill_ready();
	else if (p == P_DONE)
		fill_done();
	gtk_stack_set_visible_child_name(GTK_STACK(stack), PAGE_ID[p]);

	gtk_widget_set_visible(back_btn, p > P_INTRO && p < P_INSTALL);
	gtk_widget_set_visible(go_btn, p != P_INSTALL);
	gtk_widget_set_visible(extra_btn, p == P_DONE);
	gtk_widget_set_sensitive(go_btn, TRUE);
	sui_class(go_btn, "suggested-action");
	const char *go = p == P_READY ? "Install…" : p == P_DONE ? "Restart" : p == P_FAILED ? "Quit" : "Continue";
	gtk_button_set_label(GTK_BUTTON(go_btn), go);
	if (p == P_DEST)
		dest_update();
	gtk_widget_grab_default(go_btn);
	if (p != P_INSTALL)
		gtk_widget_grab_focus(go_btn);
	/* For the tests' pictures: the page shown, on standard error. */
	if (g_getenv("G4_SETUP_SAY_PAGE"))
		g_printerr("page: %s\n", PAGE_ID[p]);
}

static gboolean wants_macos_page(void)
{
	const MacOs *m = chosen ? disk_macosx(chosen) : NULL;
	return use_free && m;
}

static void restart(void)
{
	if (g_getenv("G4_INSTALL_BACKEND")) {
		gtk_main_quit();
		return;
	}
	const char *argv[] = {"sudo", "-n", "/sbin/reboot", NULL};
	if (!g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL)) {
		const char *a2[] = {"loginctl", "reboot", NULL};
		g_spawn_async(NULL, (char **)a2, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
	}
}

static void on_go(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	switch (page) {
	case P_INTRO: show_page(P_LICENCE); break;
	case P_LICENCE: show_page(P_DEST); break;
	case P_DEST:
		if (chosen && disk_big_enough(chosen))
			show_page(wants_macos_page() ? P_MACOS : P_READY);
		break;
	case P_MACOS: show_page(P_READY); break;
	case P_READY: ask_to_install(); break;
	case P_DONE: restart(); break;
	case P_FAILED: gtk_main_quit(); break;
	}
}

static void on_back(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	switch (page) {
	case P_LICENCE: show_page(P_INTRO); break;
	case P_DEST: show_page(P_LICENCE); break;
	case P_MACOS: show_page(P_DEST); break;
	case P_READY: show_page(wants_macos_page() ? P_MACOS : P_DEST); break;
	}
}

static void on_not_now(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	gtk_main_quit();
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	if (!installing)
		return FALSE;
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(win), GTK_DIALOG_MODAL, GTK_MESSAGE_INFO, GTK_BUTTONS_OK,
					      "G4 Linux is being installed.");
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "Stopping now would leave the disk half-written. "
						 "The installer closes by itself when it has finished.");
	gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	return TRUE;
}

static const char *INSTALLER_CSS =
	".gi-sidebar { background-color: alpha(@g4_text, .03); border-right: 1px solid @g4_separator; }"
	".gi-step { font-size: 13px; color: @g4_text_secondary; }"
	".gi-step.gi-past { color: @g4_text; }"
	".gi-step.gi-current { color: @g4_text; font-weight: 600; }"
	".gi-bottom { border-top: 1px solid @g4_separator; }"
	"flowboxchild { border-radius: 8px; padding: 6px; }"
	"flowboxchild:selected { background-color: alpha(@g4_accent, .18); }"
	"flowboxchild:selected label { color: @g4_text; }";

int main(int argc, char **argv)
{
	gtk_init(&argc, &argv);
	g_set_prgname("g4-installer");
	g_set_application_name("Install G4 Linux");
	sui_init(FALSE);
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, INSTALLER_CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(win), "Install G4 Linux");
	gtk_window_set_icon_name(GTK_WINDOW(win), "g4-install");
	gtk_window_set_resizable(GTK_WINDOW(win), FALSE);
	gtk_window_set_position(GTK_WINDOW(win), GTK_WIN_POS_CENTER);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete), NULL);
	g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), NULL);

	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_container_add(GTK_CONTAINER(win), outer);

	/* The steps */
	GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	sui_class(side, "gi-sidebar");
	gtk_widget_set_size_request(side, 186, -1);
	gtk_widget_set_app_paintable(side, FALSE);
	g_signal_connect(side, "draw", G_CALLBACK(on_sidebar_draw), NULL);
	gtk_widget_set_margin_top(side, 0);
	GtkWidget *steps = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_set_margin_top(steps, 52);
	gtk_widget_set_margin_start(steps, 22);
	for (int i = 0; i < N_STEPS; i++) {
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
		step_dot[i] = gtk_drawing_area_new();
		gtk_widget_set_size_request(step_dot[i], 12, 18);
		g_signal_connect(step_dot[i], "draw", G_CALLBACK(on_dot_draw), GINT_TO_POINTER(i));
		step_label[i] = sui_label(STEPS[i], "gi-step", 0, 0);
		gtk_box_pack_start(GTK_BOX(row), step_dot[i], FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(row), step_label[i], FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(steps), row, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(side), steps, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), side, FALSE, FALSE, 0);

	/* The page, and the buttons under it */
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	gtk_stack_set_transition_duration(GTK_STACK(stack), 160);
	gtk_widget_set_size_request(stack, 556, 432);
	gtk_container_set_border_width(GTK_CONTAINER(stack), 0);
	GtkWidget *(*build[N_PAGES])(void) = {build_intro, build_licence, build_dest, build_macos, build_ready, build_install, NULL, NULL};
	for (int i = 0; i < N_PAGES; i++) {
		GtkWidget *pg = build[i] ? build[i]() : i == P_DONE ? result_page("The installation was completed successfully.", TRUE, &done_text)
									: result_page("The installation failed.", FALSE, &fail_text);
		gtk_widget_set_margin_top(pg, 22);
		gtk_widget_set_margin_bottom(pg, 16);
		gtk_widget_set_margin_start(pg, 26);
		gtk_widget_set_margin_end(pg, 26);
		gtk_stack_add_named(GTK_STACK(stack), pg, PAGE_ID[i]);
	}
	gtk_box_pack_start(GTK_BOX(right), stack, TRUE, TRUE, 0);
	GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	sui_class(bottom, "gi-bottom");
	sui_class(bottom, "gs-buttons");
	gtk_container_set_border_width(GTK_CONTAINER(bottom), 14);
	gtk_widget_set_size_request(bottom, -1, 58);     /* (the same height while the buttons are away) */
	extra_btn = sui_button("Not Now", NULL, G_CALLBACK(on_not_now), NULL);
	back_btn = sui_button("Go Back", NULL, G_CALLBACK(on_back), NULL);
	go_btn = sui_button("Continue", "suggested-action", G_CALLBACK(on_go), NULL);
	gtk_widget_set_can_default(go_btn, TRUE);
	gtk_box_pack_end(GTK_BOX(bottom), go_btn, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bottom), back_btn, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bottom), extra_btn, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(extra_btn, TRUE);
	gtk_box_pack_start(GTK_BOX(right), bottom, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), right, TRUE, TRUE, 0);

	gtk_widget_show_all(win);
	show_page(P_INTRO);
	probe();
	gtk_main();
	return 0;
}
