/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Archive Utility's windows: the progress window (one row for each job, as the Mac
 * shows a copy: the file's icon, what is happening, a thin bar, how much is done and
 * how long is left, and a round Stop button), alerts in the Mac's words, the password
 * question, and the Open dialog for when it is started on its own. */
#include "arc.h"
#include "g4menu.h"

#include <string.h>

static GtkWidget *win, *rows;           /* the progress window, and its column of jobs */
static GList *jobs;                     /* Job *: every job not finished yet */
static guint tick_id;
static int asking;                      /* password questions open */
static gboolean quitting;               /* told to stop (logging out): no more questions */

static void add_row(Job *j);

/* ---- Alerts ---- */

/* A dialog laid out as the Mac's alerts are: the program's icon on the left, the
 * message in bold, the explanation under it, the buttons at the bottom right. */
static GtkWidget *alert_new(const char *primary, const char *secondary, GtkWidget **box_out)
{
	GtkWidget *d = gtk_dialog_new();
	gtk_window_set_title(GTK_WINDOW(d), "Archive Utility");
	gtk_window_set_icon_name(GTK_WINDOW(d), "g4-archives");
	gtk_window_set_resizable(GTK_WINDOW(d), FALSE);
	gtk_window_set_application(GTK_WINDOW(d), arc_app);
	gtk_style_context_add_class(gtk_widget_get_style_context(d), "g4-archive-alert");
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	gtk_container_set_border_width(GTK_CONTAINER(h), 18);
	GtkWidget *icon = gtk_image_new_from_icon_name("g4-archives", GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(icon), 64);
	gtk_widget_set_valign(icon, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(h), icon, FALSE, FALSE, 0);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	GtkWidget *p = gtk_label_new(primary);
	gtk_style_context_add_class(gtk_widget_get_style_context(p), "primary");
	gtk_label_set_line_wrap(GTK_LABEL(p), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(p), 46);
	gtk_label_set_xalign(GTK_LABEL(p), 0);
	gtk_box_pack_start(GTK_BOX(v), p, FALSE, FALSE, 0);
	if (secondary) {
		GtkWidget *s = gtk_label_new(secondary);
		gtk_style_context_add_class(gtk_widget_get_style_context(s), "secondary");
		gtk_label_set_line_wrap(GTK_LABEL(s), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(s), 50);
		gtk_label_set_xalign(GTK_LABEL(s), 0);
		gtk_box_pack_start(GTK_BOX(v), s, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(h), v, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(area), h, TRUE, TRUE, 0);
	if (box_out)
		*box_out = v;
	return d;
}

static void on_alert_done(GtkDialog *d, int response, gpointer data)
{
	(void)response; (void)data;
	gtk_widget_destroy(GTK_WIDGET(d));
	g_application_release(G_APPLICATION(arc_app));
}

void arc_error(const char *primary, const char *secondary)
{
	if (quitting)
		return;
	g_autofree char *sec = secondary ? g_strdup_printf("(%s)", secondary) : NULL;
	GtkWidget *d = alert_new(primary, sec, NULL);
	GtkWidget *ok = gtk_dialog_add_button(GTK_DIALOG(d), "OK", GTK_RESPONSE_OK);
	gtk_style_context_add_class(gtk_widget_get_style_context(ok), "default");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	g_signal_connect(d, "response", G_CALLBACK(on_alert_done), NULL);
	g_application_hold(G_APPLICATION(arc_app));
	gtk_widget_show_all(d);
	gtk_window_present(GTK_WINDOW(d));
}

/* ---- The password question (asked from a job's thread) ---- */

static void pw_answer(Job *j, char *answer)
{
	GtkWidget *d = j->pw_dialog;
	j->pw_dialog = NULL;
	if (!answer)
		g_cancellable_cancel(j->cancel);
	g_mutex_lock(&j->lock);
	j->pw_answer = answer;
	j->pw_waiting = FALSE;
	g_cond_signal(&j->pw_cond);
	g_mutex_unlock(&j->lock);
	if (d) {
		asking--;
		gtk_widget_destroy(d);
		g_application_release(G_APPLICATION(arc_app));
	}
}

static void on_pw_response(GtkDialog *d, int response, Job *j)
{
	GtkEntry *e = g_object_get_data(G_OBJECT(d), "entry");
	pw_answer(j, response == GTK_RESPONSE_OK ? g_strdup(gtk_entry_get_text(e)) : NULL);
}

static gboolean pw_show(gpointer data)
{
	Job *j = data;
	if (g_cancellable_is_cancelled(j->cancel)) {
		pw_answer(j, NULL);
		return G_SOURCE_REMOVE;
	}
	g_autofree char *primary = g_strdup_printf("Enter the password for “%s”.", j->name);
	GtkWidget *v;
	GtkWidget *d = alert_new(primary, j->pw_tries ? "That password isn't right. Try again."
						      : "It is protected by a password.", &v);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(e), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_box_pack_start(GTK_BOX(v), e, FALSE, FALSE, 4);
	g_object_set_data(G_OBJECT(d), "entry", e);
	gtk_dialog_add_button(GTK_DIALOG(d), "Stop", GTK_RESPONSE_CANCEL);
	GtkWidget *ok = gtk_dialog_add_button(GTK_DIALOG(d), "OK", GTK_RESPONSE_OK);
	gtk_style_context_add_class(gtk_widget_get_style_context(ok), "default");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	g_signal_connect(d, "response", G_CALLBACK(on_pw_response), j);
	/* Asked over the job's row, as a sheet over the progress window on the Mac. */
	if (!j->row) {
		if (j->show_id)
			g_source_remove(j->show_id);
		j->show_id = 0;
		add_row(j);
	}
	gtk_window_set_transient_for(GTK_WINDOW(d), GTK_WINDOW(win));
	gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER_ON_PARENT);
	j->pw_dialog = d;
	asking++;
	g_application_hold(G_APPLICATION(arc_app));
	gtk_widget_show_all(d);
	gtk_window_present(GTK_WINDOW(d));
	gtk_widget_grab_focus(e);
	return G_SOURCE_REMOVE;
}

char *arc_ask_password(Job *j)
{
	g_mutex_lock(&j->lock);
	j->pw_waiting = TRUE;
	g_mutex_unlock(&j->lock);
	g_main_context_invoke(NULL, pw_show, j);
	g_mutex_lock(&j->lock);
	while (j->pw_waiting)
		g_cond_wait(&j->pw_cond, &j->lock);
	char *answer = j->pw_answer;
	j->pw_answer = NULL;
	g_mutex_unlock(&j->lock);
	return answer;
}

/* ---- The progress window ---- */

/* "About 5 seconds", "About a minute", "About 3 minutes". */
static char *time_left(double secs)
{
	if (secs < 60) {
		int s = MAX(5, ((int)secs + 4) / 5 * 5);
		return s >= 60 ? g_strdup("About a minute") : g_strdup_printf("About %d seconds", s);
	}
	if (secs < 90)
		return g_strdup("About a minute");
	if (secs < 2 * 3600)
		return g_strdup_printf("About %d minutes", (int)(secs / 60 + .5));
	return g_strdup_printf("About %d hours", (int)(secs / 3600 + .5));
}

static void sync_row(Job *j)
{
	g_mutex_lock(&j->lock);
	guint64 done = j->done, total = j->total;
	g_autofree char *note = g_strdup(j->note);
	g_mutex_unlock(&j->lock);
	if (g_cancellable_is_cancelled(j->cancel)) {
		gtk_label_set_text(GTK_LABEL(j->detail), "Stopping…");
		return;
	}
	if (!total) {
		gtk_progress_bar_pulse(GTK_PROGRESS_BAR(j->bar));
		gtk_label_set_text(GTK_LABEL(j->detail), note ? note : "");
		return;
	}
	gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(j->bar), (double)done / total);
	g_autofree char *d = g_format_size(done), *t = g_format_size(total);
	double secs = (g_get_monotonic_time() - j->started) / 1e6;
	g_autofree char *text = NULL;
	if (note && !done)
		text = g_strdup(note);
	else if (secs >= 1.5 && done > 0 && done < total) {
		g_autofree char *left = time_left(secs * (total - done) / done);
		text = g_strdup_printf("%s of %s — %s", d, t, left);
	} else {
		text = g_strdup_printf("%s of %s", d, t);
	}
	gtk_label_set_text(GTK_LABEL(j->detail), text);
}

static gboolean on_tick(gpointer data)
{
	(void)data;
	for (GList *l = jobs; l; l = l->next) {
		Job *j = l->data;
		if (j->row)
			sync_row(j);
	}
	return G_SOURCE_CONTINUE;
}

/* The Stop button's ✕ in a grey circle, as the Mac draws it. */
static gboolean draw_stop(GtkWidget *w, cairo_t *cr, gpointer data)
{
	(void)data;
	GtkWidget *b = gtk_widget_get_parent(w);
	GtkStateFlags st = gtk_widget_get_state_flags(b);
	double s = MIN(gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	cairo_translate(cr, (gtk_widget_get_allocated_width(w) - s) / 2, (gtk_widget_get_allocated_height(w) - s) / 2);
	double g = st & GTK_STATE_FLAG_ACTIVE ? .38 : st & GTK_STATE_FLAG_PRELIGHT ? .45 : .55;
	cairo_set_source_rgb(cr, g, g, g + .02);
	cairo_arc(cr, s / 2, s / 2, s / 2, 0, 2 * G_PI);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_set_line_width(cr, s * .12);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	double a = s * .34, b2 = s * .66;
	cairo_move_to(cr, a, a);
	cairo_line_to(cr, b2, b2);
	cairo_move_to(cr, b2, a);
	cairo_line_to(cr, a, b2);
	cairo_stroke(cr);
	return TRUE;
}

static void on_stop(GtkButton *b, Job *j)
{
	(void)b;
	g_cancellable_cancel(j->cancel);
	if (j->pw_dialog)
		pw_answer(j, NULL);
	sync_row(j);
}

static gboolean on_win_delete(GtkWidget *w, GdkEvent *e, gpointer data)
{
	(void)w; (void)e; (void)data;
	/* Closing the window stops everything in it, as on the Mac. */
	for (GList *l = jobs; l; l = l->next) {
		Job *j = l->data;
		if (j->row)
			on_stop(NULL, j);
	}
	return TRUE;
}

static void ensure_window(void)
{
	if (win)
		return;
	win = gtk_application_window_new(arc_app);   /* (for the menu bar's menus) */
	gtk_window_set_title(GTK_WINDOW(win), "Archive Utility");
	gtk_window_set_icon_name(GTK_WINDOW(win), "g4-archives");
	gtk_window_set_resizable(GTK_WINDOW(win), FALSE);
	gtk_window_set_position(GTK_WINDOW(win), GTK_WIN_POS_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "g4-archive");
	g_signal_connect(win, "delete-event", G_CALLBACK(on_win_delete), NULL);
	rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), rows);
	gtk_widget_show(rows);
}

static void add_row(Job *j)
{
	ensure_window();
	GtkWidget *row = j->row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	gtk_style_context_add_class(gtk_widget_get_style_context(row), "job");
	GtkWidget *icon = gtk_image_new_from_gicon(j->icon, GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(icon), 40);
	gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(row), icon, FALSE, FALSE, 0);

	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
	gtk_widget_set_valign(v, GTK_ALIGN_CENTER);
	g_autofree char *title = j->kind == JOB_EXPAND ? g_strdup_printf("Expanding “%s”", j->name)
			       : j->paths[1] ? g_strdup_printf("Compressing %s", j->name)
			       : g_strdup_printf("Compressing “%s”", j->name);
	j->title = gtk_label_new(title);
	gtk_style_context_add_class(gtk_widget_get_style_context(j->title), "title");
	gtk_label_set_xalign(GTK_LABEL(j->title), 0);
	gtk_label_set_ellipsize(GTK_LABEL(j->title), PANGO_ELLIPSIZE_MIDDLE);
	gtk_label_set_width_chars(GTK_LABEL(j->title), 40);
	gtk_label_set_max_width_chars(GTK_LABEL(j->title), 40);
	gtk_box_pack_start(GTK_BOX(v), j->title, FALSE, FALSE, 0);
	j->bar = gtk_progress_bar_new();
	gtk_progress_bar_set_pulse_step(GTK_PROGRESS_BAR(j->bar), .08);
	gtk_box_pack_start(GTK_BOX(v), j->bar, FALSE, FALSE, 0);
	j->detail = gtk_label_new("");
	gtk_style_context_add_class(gtk_widget_get_style_context(j->detail), "detail");
	gtk_label_set_xalign(GTK_LABEL(j->detail), 0);
	gtk_label_set_ellipsize(GTK_LABEL(j->detail), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(v), j->detail, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), v, TRUE, TRUE, 0);

	j->stop = gtk_button_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(j->stop), "stop");
	gtk_widget_set_tooltip_text(j->stop, "Stop");
	gtk_widget_set_focus_on_click(j->stop, FALSE);
	gtk_widget_set_can_focus(j->stop, FALSE);       /* Return mustn't stop anything */
	gtk_widget_set_valign(j->stop, GTK_ALIGN_CENTER);
	GtkWidget *x = gtk_drawing_area_new();
	gtk_widget_set_size_request(x, 18, 18);
	g_signal_connect(x, "draw", G_CALLBACK(draw_stop), NULL);
	gtk_container_add(GTK_CONTAINER(j->stop), x);
	g_signal_connect(j->stop, "clicked", G_CALLBACK(on_stop), j);
	gtk_box_pack_start(GTK_BOX(row), j->stop, FALSE, FALSE, 0);

	gtk_box_pack_start(GTK_BOX(rows), row, FALSE, FALSE, 0);
	gtk_widget_show_all(row);
	sync_row(j);
	if (!tick_id)
		tick_id = g_timeout_add(100, on_tick, NULL);
	if (asking)
		gtk_widget_show(win);           /* leave the password question in front */
	else
		gtk_window_present(GTK_WINDOW(win));
}

static gboolean show_later(gpointer data)
{
	Job *j = data;
	j->show_id = 0;
	if (!j->finished)
		add_row(j);
	return G_SOURCE_REMOVE;
}

static void on_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)src; (void)res;
	Job *j = data;
	j->finished = TRUE;
	jobs = g_list_remove(jobs, j);
	if (j->show_id)
		g_source_remove(j->show_id);
	if (j->row) {
		gtk_widget_destroy(j->row);
		j->row = NULL;
	}
	gboolean any_shown = FALSE;
	for (GList *l = jobs; l; l = l->next)
		any_shown |= ((Job *)l->data)->row != NULL;
	if (!any_shown) {
		if (tick_id)
			g_source_remove(tick_id);
		tick_id = 0;
		if (win)
			gtk_widget_destroy(win);
		win = rows = NULL;
	} else {
		gtk_window_resize(GTK_WINDOW(win), 1, 1);   /* shrink to the jobs left */
	}
	if (j->error && g_getenv("G4_ARCHIVE_SAY"))
		g_print("error: %s: %s\n", j->name, j->error);
	if (j->error) {
		g_autofree char *primary = j->kind == JOB_EXPAND
			? g_strdup_printf("Unable to expand “%s” into “%s”.", j->name, j->dir_name)
			: j->paths[1] ? g_strdup_printf("Unable to compress %s.", j->name)
			: g_strdup_printf("Unable to compress “%s”.", j->name);
		arc_error(primary, j->error);
	}
	if (j->warning && !j->error) {
		if (g_getenv("G4_ARCHIVE_SAY"))
			g_print("warning: %s: %s\n", j->name, j->warning);
		g_autofree char *primary = g_strdup_printf("“%s” was only partly expanded.", j->name);
		arc_error(primary, j->warning);
	}
	if (j->result && g_getenv("G4_ARCHIVE_SAY"))
		g_print("%s\n", j->result);
	job_free(j);
	g_application_release(G_APPLICATION(arc_app));
	if (quitting && !jobs)
		g_application_quit(G_APPLICATION(arc_app));
}

/* Logging out, or killed: stop every job (each tidies up after itself), then quit. */
void arc_stop_all(void)
{
	quitting = TRUE;
	for (GList *l = jobs; l; l = l->next) {
		Job *j = l->data;
		g_cancellable_cancel(j->cancel);
		if (j->pw_dialog)
			pw_answer(j, NULL);
	}
	if (!jobs)
		g_application_quit(G_APPLICATION(arc_app));
}

void arc_add_job(Job *j)
{
	g_application_hold(G_APPLICATION(arc_app));
	jobs = g_list_append(jobs, j);
	job_run(j, on_done, j);
	/* Quick jobs are done before anyone could read about them. */
	j->show_id = g_timeout_add(500, show_later, j);
}

/* ---- Started on its own: choose archives to expand, or things to compress ---- */

/* GTK's file chooser sizes itself as it is shown (to what it last had, or to fit
 * everything it might show, bigger than a 1024 x 768 screen): size it after that. */
static gboolean chooser_size(gpointer data)
{
	GtkWindow *d = data;
	GdkRectangle wa = {0, 0, 1024, 740};
	GdkDisplay *dpy = gtk_widget_get_display(GTK_WIDGET(d));
	GdkMonitor *m = gdk_display_get_primary_monitor(dpy);
	if (!m)
		m = gdk_display_get_monitor(dpy, 0);
	if (m)
		gdk_monitor_get_workarea(m, &wa);
	int w = MIN(760, wa.width), h = MIN(500, wa.height - 30);
	gtk_window_resize(d, w, h);
	gtk_window_move(d, wa.x + (wa.width - w) / 2, wa.y + (wa.height - h) / 3);
	g_object_unref(d);
	return G_SOURCE_REMOVE;
}

static void on_chooser_map(GtkWidget *d, gpointer data)
{
	(void)data;
	gtk_window_resize(GTK_WINDOW(d), 760, 500);
	g_timeout_add(60, chooser_size, g_object_ref(d));
}

/* A size that leaves the Dock clear on a 1024 x 768 screen, starting in Downloads. */
static void chooser_setup(GtkWidget *d)
{
	gtk_window_set_application(GTK_WINDOW(d), arc_app);
	gtk_window_set_default_size(GTK_WINDOW(d), 760, 500);
	g_signal_connect_after(d, "map", G_CALLBACK(on_chooser_map), NULL);
	gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER);
	gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(d), TRUE);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	const char *dl = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
	g_autofree char *home_dl = g_build_filename(g_get_home_dir(), "Downloads", NULL);
	if (!dl || !g_file_test(dl, G_FILE_TEST_IS_DIR))
		dl = g_file_test(home_dl, G_FILE_TEST_IS_DIR) ? home_dl : g_get_home_dir();
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), dl);
}

enum { RESPONSE_COMPRESS = 1 };

static char **chosen_paths(GtkFileChooser *fc)
{
	GSList *files = gtk_file_chooser_get_files(fc);
	GPtrArray *paths = g_ptr_array_new();
	for (GSList *l = files; l; l = l->next) {
		char *p = g_file_get_path(l->data);
		if (p)
			g_ptr_array_add(paths, p);
	}
	g_slist_free_full(files, g_object_unref);
	g_ptr_array_add(paths, NULL);
	return (char **)g_ptr_array_free(paths, FALSE);
}

static void on_open_response(GtkDialog *d, int response, gpointer data)
{
	(void)data;
	char **paths = response == GTK_RESPONSE_ACCEPT ? chosen_paths(GTK_FILE_CHOOSER(d)) : NULL;
	gtk_widget_destroy(GTK_WIDGET(d));
	for (int i = 0; paths && paths[i]; i++) {
		char *one[] = {paths[i], NULL};
		arc_add_job(job_new(JOB_EXPAND, one));
	}
	g_strfreev(paths);
	if (response == RESPONSE_COMPRESS)
		arc_compress_dialog();
	g_application_release(G_APPLICATION(arc_app));
}

static void on_compress_response(GtkDialog *d, int response, gpointer data)
{
	(void)data;
	char **paths = response == GTK_RESPONSE_ACCEPT ? chosen_paths(GTK_FILE_CHOOSER(d)) : NULL;
	gtk_widget_destroy(GTK_WIDGET(d));
	if (paths && paths[0])
		arc_add_job(job_new(JOB_COMPRESS, paths));
	g_strfreev(paths);
	g_application_release(G_APPLICATION(arc_app));
}

void arc_compress_dialog(void)
{
	GtkWidget *d = gtk_file_chooser_dialog_new("Choose the Items to Compress", NULL, GTK_FILE_CHOOSER_ACTION_OPEN,
						   "Cancel", GTK_RESPONSE_CANCEL, "Compress", GTK_RESPONSE_ACCEPT, NULL);
	chooser_setup(d);
	g_signal_connect(d, "response", G_CALLBACK(on_compress_response), NULL);
	g_application_hold(G_APPLICATION(arc_app));
	gtk_window_present(GTK_WINDOW(d));
}

void arc_open_dialog(void)
{
	GtkWidget *d = gtk_file_chooser_dialog_new("Choose Archives to Expand", NULL, GTK_FILE_CHOOSER_ACTION_OPEN,
						   "Compress Files…", RESPONSE_COMPRESS, "Cancel", GTK_RESPONSE_CANCEL,
						   "Expand", GTK_RESPONSE_ACCEPT, NULL);
	chooser_setup(d);
	GtkFileFilter *f = gtk_file_filter_new();
	gtk_file_filter_set_name(f, "Archives");
	static const char *const PATTERNS[] = {
		"*.zip", "*.tar", "*.tar.*", "*.tgz", "*.tbz", "*.tbz2", "*.txz", "*.tzst", "*.gz", "*.bz2", "*.xz",
		"*.zst", "*.lz4", "*.lzma", "*.Z", "*.7z", "*.rar", "*.cpio", "*.iso", "*.sit", "*.sitx", "*.sea",
		"*.hqx", "*.bin", "*.cpt", "*.dmg", "*.lha", "*.lzh", "*.cab", "*.xar", "*.pkg", NULL,
	};
	for (int i = 0; PATTERNS[i]; i++) {
		g_autofree char *up = g_ascii_strup(PATTERNS[i], -1);
		gtk_file_filter_add_pattern(f, PATTERNS[i]);
		gtk_file_filter_add_pattern(f, up);
	}
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), f);
	GtkFileFilter *all = gtk_file_filter_new();
	gtk_file_filter_set_name(all, "All Files");
	gtk_file_filter_add_pattern(all, "*");
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), all);
	g_signal_connect(d, "response", G_CALLBACK(on_open_response), NULL);
	g_application_hold(G_APPLICATION(arc_app));
	gtk_window_present(GTK_WINDOW(d));
}

/* ---- Look ---- */

/* (in the theme's colours, g4_*: Light and Dark, and the accent) */
static const char CSS[] =
	"window.g4-archive { background: @g4_window; }"
	".g4-archive .job { padding: 13px 16px 12px 18px; }"
	".g4-archive .job + .job { border-top: 1px solid @g4_separator; }"
	".g4-archive .title { font-size: 13px; color: @g4_text; }"
	".g4-archive .detail { font-size: 11px; color: @g4_text_secondary; }"
	".g4-archive progressbar trough { min-height: 6px; border-radius: 3px; background-color: @g4_trough; border: none; }"
	".g4-archive progressbar progress { min-height: 6px; border-radius: 3px; background-color: @g4_accent; border: none; }"
	".g4-archive button.stop { padding: 0; margin: 0 0 0 6px; min-width: 20px; min-height: 20px; border: none;"
	"  background: none; box-shadow: none; outline: none; }"
	".g4-archive-alert .primary { font-weight: 700; font-size: 13px; }"
	".g4-archive-alert .secondary { font-size: 12px; color: @g4_text_secondary; }"
	".g4-archive-alert .dialog-action-area { padding: 0 18px 16px; }"
	".g4-archive-alert .dialog-action-area button { min-width: 72px; }";

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win,
 * and under any other theme no window of ours goes black for want of a name. */
static void g4_colour_fallback(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

/* ---- The menu bar's menus (g4menu.h) ---- */

static void act_expand(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; arc_open_dialog(); }
static void act_compress(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; arc_compress_dialog(); }

/* Close: the window, which stops what's in it, as its close button does */
static void act_close(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a; (void)v; (void)u;
	if (win)
		gtk_window_close(GTK_WINDOW(win));
}

/* Quit: every job stopped (each tidies up after itself), then the end */
static void act_quit(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; arc_stop_all(); }

static const GActionEntry actions[] = {
	{"expand", act_expand, NULL, NULL, NULL, {0}}, {"compress", act_compress, NULL, NULL, NULL, {0}},
	{"close", act_close, NULL, NULL, NULL, {0}}, {"quit", act_quit, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Archive Utility", NULL, NULL},
	{"Hide Archive Utility", "app.hide", "<Primary>h"}, {"-", NULL, NULL},
	{"Quit Archive Utility", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"Expand Archive…", "app.expand", "<Primary>o"}, {"Compress Files…", "app.compress", NULL},
	{"-", NULL, NULL}, {"Close", "app.close", "<Primary>w"},
};

void arc_startup(void)
{
	g_action_map_add_action_entries(G_ACTION_MAP(arc_app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(arc_app, menu, G_N_ELEMENTS(menu));
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
}
