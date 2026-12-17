/*
 * g4-help: Help Improve G4 Linux. Two ways a Mac's owner can help make G4 Linux
 * right on their model:
 *
 *   Send a Report   a few checks (sound, keys, Wi-Fi, trackpad, sleep), then
 *                   g4-report's account of the hardware and its errors, sent to
 *                   G4 Linux's website for the G4 Linux team.
 *   Help Session    the G4 Linux team works on this Mac over the internet
 *                   (g4-help-agent). Its owner sees here whether the team is
 *                   connected, what they found and fixed, and every command they
 *                   ran; Stop ends it at once.
 *
 * It comes from the App Store while G4 Linux is being tuned, model by model.
 *
 *   g4-help                (the menu bar's help-session sign opens it too)
 */
#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DATA "/usr/share/g4linux"
#define STATE_DIR "/var/lib/g4-help"
#define AGENT "/usr/bin/g4-help-agent"
#define STOPPER "/usr/libexec/g4linux/g4-help-stop"
#define REPORT "/usr/bin/g4-report"

static GtkWidget *win, *dot, *status_title, *status_detail, *running_label, *views, *switcher, *notes_page,
	*notes_box, *log_page, *log_view, *start_button, *stop_button, *report_button, *report_result;
static char *machine_name, *machine_detail, *machine_icon;
static gboolean busy;           /* starting or stopping */
static double dot_r = .6, dot_g = .6, dot_b = .6;
static int notes_shown = -1, commands_shown;
static gint64 log_size = -1;

/* ---- This Mac, from Open Firmware and models.txt ---- */

static void find_machine(void)
{
	g_autofree char *id = NULL, *table = NULL;
	if (g_file_get_contents("/proc/device-tree/model", &id, NULL, NULL))
		g_strstrip(id);
	if (g_getenv("G4_HELP_MODEL"))          /* the preview, on the iMac */
		g_free(id), id = g_strdup(g_getenv("G4_HELP_MODEL"));
	if (id && g_file_get_contents(DATA "/models.txt", &table, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(table, "\n", -1);
		for (char **l = lines; *l && !machine_name; l++) {
			g_auto(GStrv) f = g_strsplit(*l, "|", 4);
			if (g_strv_length(f) == 4 && !strcmp(f[0], id)) {
				machine_icon = g_strdup(f[1]);
				machine_name = g_strdup(f[2]);
				machine_detail = g_strdup(f[3]);
			}
		}
	}
	if (!machine_name) {
		machine_icon = g_strdup("computer");
		machine_name = g_strdup("This Mac");
		machine_detail = g_strdup(id ? id : "");
	}
}

static GtkWidget *machine_picture(int size)
{
	g_autofree char *file = g_strdup_printf(DATA "/icons/models/%s.png", machine_icon);
	GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(file, size, size, TRUE, NULL);
	if (!p)
		p = gdk_pixbuf_new_from_file_at_scale(DATA "/icons/powerbook.png", size, size, TRUE, NULL);
	if (!p)
		p = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), "computer-laptop", size, 0, NULL);
	GtkWidget *img = p ? gtk_image_new_from_pixbuf(p) : gtk_image_new_from_icon_name("computer", GTK_ICON_SIZE_DIALOG);
	if (p)
		g_object_unref(p);
	return img;
}

/* ---- The session, as g4-help-agent writes it down ---- */

static GHashTable *read_state(void)
{
	GHashTable *s = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_autofree char *text = NULL;
	if (g_file_get_contents(STATE_DIR "/state", &text, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
		for (char **l = lines; *l; l++) {
			char *eq = strchr(*l, '=');
			if (eq)
				g_hash_table_insert(s, g_strndup(*l, eq - *l), g_strdup(eq + 1));
		}
	}
	return s;
}

static const char *get(GHashTable *s, const char *k)
{
	const char *v = g_hash_table_lookup(s, k);
	return v ? v : "";
}

/* Is the agent there? (It is root's: kill says "not yours", not "no such process".) */
static gboolean agent_running(void)
{
	g_autofree char *pid = NULL;
	if (!g_file_get_contents(STATE_DIR "/agent.pid", &pid, NULL, NULL))
		return FALSE;
	long n = strtol(pid, NULL, 10);
	return n > 0 && (kill(n, 0) == 0 || errno == EPERM);
}

static char *span(long seconds)
{
	if (seconds < 90)
		return g_strdup_printf("%ld seconds", MAX(seconds, 1));
	if (seconds < 5400)
		return g_strdup_printf("%ld minutes", (seconds + 30) / 60);
	long h = seconds / 3600, m = seconds % 3600 / 60;
	return m ? g_strdup_printf("%ld h %ld min", h, m) : g_strdup_printf("%ld hours", h);
}

static void set_dot(double r, double g, double b)
{
	if (dot_r == r && dot_g == g && dot_b == b)
		return;
	dot_r = r, dot_g = g, dot_b = b;
	gtk_widget_queue_draw(dot);
}

/* What the agent has written, in brief: the files' times and sizes, and whether it
 * runs. The window is only redrawn when this changes (or every half minute, for the
 * time left), so it costs a G4 nothing while it waits. */
static char *signature(void)
{
	GString *g = g_string_new(NULL);
	const char *files[] = {"state", "notes", "log", "agent.pid"};
	for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
		g_autofree char *f = g_build_filename(STATE_DIR, files[i], NULL);
		GStatBuf st;
		if (g_stat(f, &st) == 0)
			g_string_append_printf(g, "%ld.%ld:%ld;", (long)st.st_mtime, (long)st.st_size, (long)st.st_ino);
		else
			g_string_append(g, "-;");
	}
	return g_string_free(g, FALSE);
}

static gboolean on_dot_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double s = gtk_widget_get_allocated_height(w);
	cairo_arc(cr, s / 2, s / 2, s / 2 - 1.5, 0, 2 * G_PI);
	cairo_set_source_rgb(cr, dot_r, dot_g, dot_b);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .25);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	return TRUE;
}

static void markup(GtkWidget *label, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	g_autofree char *m = g_markup_vprintf_escaped(fmt, ap);
	va_end(ap);
	gtk_label_set_markup(GTK_LABEL(label), m);
}

/* What the team found and fixed, newest last. */
static void show_notes(gboolean *arrived)
{
	g_autofree char *text = NULL;
	g_file_get_contents(STATE_DIR "/notes", &text, NULL, NULL);
	g_auto(GStrv) lines = g_strsplit(text ? text : "", "\n", -1);
	int n = 0;
	for (char **l = lines; *l; l++)
		n += **l != 0;
	if (n == notes_shown)
		return;
	*arrived = notes_shown >= 0 && n > notes_shown;
	notes_shown = n;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(notes_box));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	for (char **l = lines; *l; l++) {
		if (!**l)
			continue;
		char *tab = strchr(*l, '\t');
		const char *kind = tab ? (*tab = 0, *l) : "info", *what = tab ? tab + 1 : *l;
		const char *word = "Note", *colour = "#3b6fb6";
		if (!strcmp(kind, "found"))
			word = "Found", colour = "#b8730a";
		else if (!strcmp(kind, "fixed"))
			word = "Fixed", colour = "#2e8b3e";
		GtkWidget *row = gtk_label_new(NULL);
		markup(row, "<span foreground='%s' weight='bold'>%s</span>   %s", colour, word, what);
		gtk_label_set_xalign(GTK_LABEL(row), 0);
		gtk_label_set_line_wrap(GTK_LABEL(row), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(row), 62);
		gtk_box_pack_start(GTK_BOX(notes_box), row, FALSE, FALSE, 0);
	}
	gtk_widget_show_all(notes_box);
	g_autofree char *title = g_strdup_printf("Found and Fixed (%d)", n);
	gtk_container_child_set(GTK_CONTAINER(views), notes_page, "title", title, NULL);
	if (*arrived)
		gtk_stack_set_visible_child(GTK_STACK(views), notes_page);
}

/* Every command the team ran, as it ran. */
static void show_log(void)
{
	g_autofree char *text = NULL;
	gsize size = 0;
	g_file_get_contents(STATE_DIR "/log", &text, &size, NULL);
	if ((gint64)size == log_size)
		return;
	log_size = size;
	GString *out = g_string_new(NULL);
	int count = 0;
	g_auto(GStrv) lines = g_strsplit(text ? text : "", "\n", -1);
	for (char **l = lines; *l; l++) {
		g_auto(GStrv) f = g_strsplit(*l, "\t", 3);
		if (!f[0] || !f[1])
			continue;
		if (!strcmp(f[0], "ran")) {
			g_string_append_printf(out, "%s› %s", out->len ? "\n" : "", f[1]);
			count++;
		} else if (!strcmp(f[0], "done") && f[2]) {
			double s = g_ascii_strtod(f[2], NULL) / 1000;
			if (strcmp(f[1], "0"))
				g_string_append_printf(out, "   (exit %s, %.1f s)", f[1], s);
			else
				g_string_append_printf(out, "   (%.1f s)", s);
		} else if (!strcmp(f[0], "put")) {
			g_string_append_printf(out, "%s› copied a file to %s", out->len ? "\n" : "", f[1]);
			count++;
		} else if (!strcmp(f[0], "sent")) {
			g_string_append_printf(out, "%s› sent %s to the team", out->len ? "\n" : "", f[1]);
			count++;
		} else if (!strcmp(f[0], "refused")) {
			g_string_append_printf(out, "%s✕ refused %s", out->len ? "\n" : "", f[1]);
		}
	}
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(log_view)), out->str, -1);
	g_autofree char *title = g_strdup_printf("Everything Run (%d)", count);
	gtk_container_child_set(GTK_CONTAINER(views), log_page, "title", title, NULL);
	commands_shown = count + (strstr(out->str, "refused") != NULL);
	g_string_free(out, TRUE);
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(log_view));
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(b, &end);
	gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(log_view), &end, 0, FALSE, 0, 0);
}

static gboolean refresh(gpointer u)
{
	static char *last;
	static gint64 drawn;
	gint64 now_us = g_get_monotonic_time();
	g_autofree char *sig = signature();
	if (u && !busy && last && !strcmp(sig, last) && now_us - drawn < 30 * G_USEC_PER_SEC)
		return G_SOURCE_CONTINUE;
	g_free(last);
	last = g_strdup(sig);
	drawn = now_us;
	g_autoptr(GHashTable) s = read_state();
	const char *status = get(s, "status"), *id = get(s, "id"), *error = get(s, "error");
	gboolean alive = agent_running();
	if (!*status || (!alive && strcmp(status, "error") && strcmp(status, "paused")))
		status = *status ? "ended" : "off";
	long now = time(NULL), left = atol(get(s, "expires")) - now;
	long checked = atol(get(s, "checked")), ago = atol(get(s, "team_ago"));
	if (*get(s, "team_ago") && ago >= 0 && checked)
		ago += now - checked;
	g_autofree char *left_text = span(left), *ago_text = span(ago);
	gboolean active = !strcmp(status, "connecting") || !strcmp(status, "waiting") || !strcmp(status, "working") ||
			  !strcmp(status, "reconnecting") || !strcmp(status, "paused");

	if (!strcmp(status, "connecting")) {
		set_dot(.92, .66, .13);
		markup(status_title, "<b>Connecting to G4 Linux…</b>");
		gtk_label_set_text(GTK_LABEL(status_detail), "");
	} else if (!strcmp(status, "waiting") || (!strcmp(status, "working") && (ago < 0 || ago > 120))) {
		set_dot(.20, .72, .29);
		markup(status_title, "<b>Connected</b>: %s", !strcmp(status, "waiting") ? "waiting for the G4 Linux team"
		       : "the G4 Linux team has stepped away");
		markup(status_detail, "This session's code is <b>%s</b>. It ends by itself in %s.", id, left_text);
	} else if (!strcmp(status, "working")) {
		set_dot(.20, .72, .29);
		markup(status_title, "<b>Connected</b>: the G4 Linux team is working on this Mac");
		markup(status_detail, "Session <b>%s</b>, %s left.", id, left_text);
	} else if (!strcmp(status, "reconnecting")) {
		set_dot(.92, .66, .13);
		markup(status_title, "<b>Reconnecting…</b>");
		markup(status_detail, "This Mac can't reach G4 Linux's website just now (%s). It keeps trying.", error);
	} else if (!strcmp(status, "paused")) {
		set_dot(.92, .66, .13);
		markup(status_title, "<b>Paused</b> while the Mac restarts");
		markup(status_detail, "Session %s carries on once the Mac is back up.", id);
	} else if (!strcmp(status, "error")) {
		set_dot(.85, .22, .2);
		markup(status_title, "<b>Couldn't connect</b>");
		markup(status_detail, "%s", *error ? error : "G4 Linux's website didn't answer. Is this Mac online?");
	} else if (!strcmp(status, "ended")) {
		set_dot(.6, .6, .6);
		markup(status_title, "<b>Not connected</b>: the session has ended");
		gtk_label_set_text(GTK_LABEL(status_detail), notes_shown > 0 ? "What the team found and fixed is below." : "");
	} else {
		set_dot(.6, .6, .6);
		markup(status_title, "<b>Not connected</b>");
		gtk_label_set_text(GTK_LABEL(status_detail),
				   "Start a session and the G4 Linux team can look into and fix problems on this Mac while you watch. "
				   "Every command they run shows here, and Stop ends it at once. It lasts up to four hours, "
				   "and carries on if the Mac restarts.");
	}
	const char *running = get(s, "running");
	if (active && *running)
		markup(running_label, "<small>Running now:  <tt>%s</tt></small>", running);
	gtk_widget_set_visible(running_label, active && *running);
	gtk_widget_set_visible(start_button, !active);
	gtk_widget_set_visible(stop_button, active);
	gtk_widget_set_sensitive(start_button, !busy);
	gtk_widget_set_sensitive(stop_button, !busy);

	gboolean arrived = FALSE;
	show_notes(&arrived);
	show_log();
	gboolean any = notes_shown > 0 || commands_shown > 0;
	gtk_widget_set_visible(switcher, any);
	gtk_widget_set_visible(views, any);
	if (arrived)              /* something found or fixed: show its owner */
		gtk_window_present(GTK_WINDOW(win));
	return G_SOURCE_CONTINUE;
}

/* ---- Starting and stopping, as root (pkexec asks for the owner's password) ---- */

static void on_started(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autofree char *out = NULL, *err = NULL;
	GSubprocess *p = G_SUBPROCESS(o);
	busy = FALSE;
	if (g_subprocess_communicate_utf8_finish(p, res, &out, &err, NULL) && g_subprocess_get_exit_status(p) != 0) {
		int code = g_subprocess_get_exit_status(p);
		/* 126 and 127: pkexec, when the password was not given. */
		const char *why = code == 126 || code == 127 ? "The session needs your password to start." : (err && *err ? err : "");
		GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(win), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK,
						      "The help session didn't start");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", why);
		gtk_dialog_run(GTK_DIALOG(d));
		gtk_widget_destroy(d);
	}
	refresh(NULL);
}

static void as_root(const char *const *argv)
{
	g_autoptr(GError) e = NULL;
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e);
	if (!p) {
		g_warning("%s", e->message);
		return;
	}
	busy = TRUE;
	g_subprocess_communicate_utf8_async(p, NULL, NULL, on_started, NULL);
	refresh(NULL);
}

static void on_start(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(win), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
					      "Let the G4 Linux team work on this Mac?");
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
		"While the session runs, the team can run any command on this Mac, as its administrator, to find and "
		"fix problems: you will see every one here. They can't see your screen, and they look only at what "
		"they need. Stop ends the session at once.");
	gtk_dialog_add_buttons(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL, "Start Session", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	if (r != GTK_RESPONSE_ACCEPT)
		return;
	notes_shown = -1, log_size = -1;
	const char *argv[] = {"pkexec", AGENT, "start", NULL};
	as_root(argv);
}

static void on_stop(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	const char *argv[] = {"pkexec", STOPPER, NULL};
	as_root(argv);
}

/* ---- Send a Report: the checks, then g4-report ---- */

typedef struct {
	const char *key, *title, *text, *action;
	const char *answers[3];           /* the buttons; the answers recorded are their labels, lowercased */
} Check;

static const Check CHECKS[] = {
	{"sound", "Sound", "Press Play: G4 Linux's chime should come from the speakers (or headphones).", "Play",
	 {"Heard It", "Silence", NULL}},
	{"volume_keys", "Volume keys", "Press the keys with the speaker symbols. A picture of the volume should "
	 "appear, and the sound get louder, quieter and mute.", NULL, {"They Work", "They Don't", NULL}},
	{"brightness_keys", "Brightness keys", "Press the keys with the sun symbols. The screen should get "
	 "brighter and dimmer.", NULL, {"They Work", "They Don't", NULL}},
	{"wifi", "Wi-Fi", NULL, NULL, {"It Works", "It Doesn't", "Didn't Try"}},
	{"trackpad", "Trackpad", "Move the pointer, tap to click, and drag a window by its title. Does it all "
	 "feel right?", NULL, {"Yes", "No", NULL}},
	{"sleep", "Sleep", "Close the lid for ten seconds and open it again (or choose Sleep from the G4 menu, "
	 "then press a key). Did the Mac wake up properly, with its screen, sound and Wi-Fi?", NULL,
	 {"Yes", "No", "Didn't Try"}},
};
#define N_CHECKS ((int)G_N_ELEMENTS(CHECKS))

static struct {
	GtkWidget *win, *title, *text, *action, *answers, *other, *other_scroll, *send, *spin, *step;
	int at;
	char *answer[N_CHECKS];
} rep;

static char *wifi_text(void)
{
	g_autoptr(GDir) d = g_dir_open("/sys/class/net", 0, NULL);
	const char *n;
	while (d && (n = g_dir_read_name(d))) {
		g_autofree char *phy = g_strdup_printf("/sys/class/net/%s/phy80211", n);
		if (g_file_test(phy, G_FILE_TEST_EXISTS))
			return g_strdup("This Mac's Wi-Fi card is working. Can you join your network from the Wi-Fi "
					"menu, and open web pages?");
	}
	return g_strdup("G4 Linux found no working Wi-Fi card. If this Mac has an AirPort card, choose "
			"\"It Doesn't\".");
}

static void play_chime(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	const char *argv[] = {"aplay", "-q", DATA "/sounds/welcome.wav", NULL};
	g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
		      NULL, NULL, NULL, NULL);
}

static void on_answer(GtkButton *b, gpointer u);

static void show_check(void)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(rep.answers));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_autofree char *step = g_strdup_printf("%d of %d", MIN(rep.at + 1, N_CHECKS + 1), N_CHECKS + 1);
	gtk_label_set_text(GTK_LABEL(rep.step), step);
	if (rep.at < N_CHECKS) {
		const Check *c = &CHECKS[rep.at];
		markup(rep.title, "<span size='15000' weight='600'>%s</span>", c->title);
		g_autofree char *wifi = !strcmp(c->key, "wifi") ? wifi_text() : NULL;
		gtk_label_set_text(GTK_LABEL(rep.text), wifi ? wifi : c->text);
		gtk_widget_set_visible(rep.action, c->action != NULL);
		gtk_widget_hide(rep.other_scroll);
		gtk_widget_hide(rep.send);
		for (int i = 2; i >= 0; i--)
			if (c->answers[i]) {
				GtkWidget *a = gtk_button_new_with_label(c->answers[i]);
				g_signal_connect(a, "clicked", G_CALLBACK(on_answer), (gpointer)c->answers[i]);
				gtk_box_pack_end(GTK_BOX(rep.answers), a, FALSE, FALSE, 0);
			}
		gtk_widget_show_all(rep.answers);
		return;
	}
	markup(rep.title, "<span size='15000' weight='600'>Anything else?</span>");
	gtk_label_set_text(GTK_LABEL(rep.text), "Anything else that doesn't work as it should, in your own words "
			   "(you can leave this empty). Then Send: the report holds this Mac's hardware, drivers and "
			   "error messages, without your name, files, passwords or network names.");
	gtk_widget_hide(rep.action);
	gtk_widget_show(rep.other_scroll);
	gtk_widget_show(rep.send);
	gtk_widget_grab_focus(rep.other);
}

static void on_answer(GtkButton *b, gpointer u)
{
	(void)b;
	g_free(rep.answer[rep.at]);
	rep.answer[rep.at] = g_ascii_strdown(u, -1);
	rep.at++;
	show_check();
}

static void on_sent(GObject *o, GAsyncResult *res, gpointer file)
{
	g_autofree char *out = NULL, *err = NULL;
	GSubprocess *p = G_SUBPROCESS(o);
	gboolean ran = g_subprocess_communicate_utf8_finish(p, res, &out, &err, NULL);
	g_unlink(file);
	g_free(file);
	const char *sent = out ? strstr(out, "Sent to G4 Linux: ") : NULL;
	if (ran && g_subprocess_get_exit_status(p) == 0 && sent) {
		g_autofree char *id = g_strstrip(g_strdup(sent + strlen("Sent to G4 Linux: ")));
		markup(report_result, "<span foreground='#2e8b3e' weight='bold'>Sent. Thank you!</span>  Your report is %s.", id);
		gtk_widget_destroy(rep.win);
		rep.win = NULL;
	} else {
		int code = ran ? g_subprocess_get_exit_status(p) : -1;
		g_autofree char *why = code == 126 || code == 127 ? g_strdup("The report needs your password, to read the system's logs.")
			: g_strdup(err && *err ? g_strstrip(err) : "G4 Linux's website didn't answer. Is this Mac online?");
		markup(report_result, "<span foreground='#b8730a' weight='bold'>Not sent.</span>  %s", why);
		if (rep.win) {
			gtk_widget_set_sensitive(rep.send, TRUE);
			gtk_spinner_stop(GTK_SPINNER(rep.spin));
		}
	}
	gtk_widget_show(report_result);
	gtk_widget_set_sensitive(report_button, TRUE);
}

static void on_send(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	GString *a = g_string_new(NULL);
	for (int i = 0; i < N_CHECKS; i++)
		g_string_append_printf(a, "%s=%s\n", CHECKS[i].key, rep.answer[i] ? rep.answer[i] : "skipped");
	GtkTextBuffer *tb = gtk_text_view_get_buffer(GTK_TEXT_VIEW(rep.other));
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(tb, &s, &e);
	g_autofree char *other = gtk_text_buffer_get_text(tb, &s, &e, FALSE);
	g_strdelimit(other, "\n\r", ' ');
	g_string_append_printf(a, "other=%s\n", g_strstrip(other));
	char *file = NULL;
	int fd = g_file_open_tmp("g4-help-answers-XXXXXX", &file, NULL);
	if (fd < 0) {
		g_string_free(a, TRUE);
		return;
	}
	if (write(fd, a->str, a->len) != (ssize_t)a->len)
		g_warning("could not write the answers");
	close(fd);
	g_string_free(a, TRUE);
	g_autoptr(GError) err = NULL;
	const char *argv[] = {"pkexec", REPORT, "--web", file, NULL};
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &err);
	if (!p) {
		g_unlink(file);
		g_free(file);
		return;
	}
	gtk_widget_set_sensitive(rep.send, FALSE);
	gtk_spinner_start(GTK_SPINNER(rep.spin));
	g_subprocess_communicate_utf8_async(p, NULL, NULL, on_sent, file);
}

static void on_report(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (rep.win) {
		gtk_window_present(GTK_WINDOW(rep.win));
		return;
	}
	rep.at = 0;
	rep.win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(rep.win), "Send a Report");
	gtk_window_set_transient_for(GTK_WINDOW(rep.win), GTK_WINDOW(win));
	gtk_window_set_position(GTK_WINDOW(rep.win), GTK_WIN_POS_CENTER_ON_PARENT);
	gtk_window_set_type_hint(GTK_WINDOW(rep.win), GDK_WINDOW_TYPE_HINT_DIALOG);
	gtk_window_set_default_size(GTK_WINDOW(rep.win), 460, -1);
	gtk_window_set_resizable(GTK_WINDOW(rep.win), FALSE);
	g_signal_connect(rep.win, "destroy", G_CALLBACK(gtk_widget_destroyed), &rep.win);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_container_set_border_width(GTK_CONTAINER(box), 20);
	gtk_container_add(GTK_CONTAINER(rep.win), box);
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	rep.title = gtk_label_new(NULL);
	rep.step = gtk_label_new(NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(rep.step), "dim-label");
	gtk_box_pack_start(GTK_BOX(head), rep.title, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(head), rep.step, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);
	rep.text = gtk_label_new(NULL);
	gtk_label_set_line_wrap(GTK_LABEL(rep.text), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(rep.text), 52);
	gtk_label_set_xalign(GTK_LABEL(rep.text), 0);
	gtk_box_pack_start(GTK_BOX(box), rep.text, FALSE, FALSE, 0);
	rep.action = gtk_button_new_with_label("Play");
	gtk_widget_set_halign(rep.action, GTK_ALIGN_START);
	g_signal_connect(rep.action, "clicked", G_CALLBACK(play_chime), NULL);
	gtk_box_pack_start(GTK_BOX(box), rep.action, FALSE, FALSE, 0);
	rep.other = gtk_text_view_new();
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(rep.other), GTK_WRAP_WORD_CHAR);
	rep.other_scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(rep.other_scroll), GTK_SHADOW_IN);
	gtk_widget_set_size_request(rep.other_scroll, -1, 90);
	gtk_container_add(GTK_CONTAINER(rep.other_scroll), rep.other);
	gtk_box_pack_start(GTK_BOX(box), rep.other_scroll, FALSE, FALSE, 0);
	GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	rep.spin = gtk_spinner_new();
	rep.answers = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	rep.send = gtk_button_new_with_label("Send Report");
	gtk_style_context_add_class(gtk_widget_get_style_context(rep.send), "suggested-action");
	g_signal_connect(rep.send, "clicked", G_CALLBACK(on_send), NULL);
	gtk_box_pack_start(GTK_BOX(foot), rep.spin, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(foot), rep.send, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(foot), rep.answers, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), foot, FALSE, FALSE, 6);
	gtk_widget_show_all(rep.win);
	show_check();
	gtk_widget_set_sensitive(report_button, TRUE);
}

/* ---- The window ---- */

static GtkWidget *section(GtkWidget *box, const char *title)
{
	GtkWidget *frame = gtk_frame_new(NULL), *label = gtk_label_new(NULL);
	markup(label, "<b>%s</b>", title);
	gtk_frame_set_label_widget(GTK_FRAME(frame), label);
	GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(inner), 12);
	gtk_container_add(GTK_CONTAINER(frame), inner);
	gtk_box_pack_start(GTK_BOX(box), frame, FALSE, FALSE, 0);
	return inner;
}

static GtkWidget *wrapped(const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 64);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	return l;
}

static gboolean on_close(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	if (!agent_running())
		return FALSE;
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(win), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
					      "The help session is still running");
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
		"It carries on while this window is closed: the help sign in the menu bar shows it, and opens this "
		"window again.");
	gtk_dialog_add_buttons(GTK_DIALOG(d), "End Session", GTK_RESPONSE_REJECT, "Keep It Running", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	if (r == GTK_RESPONSE_REJECT) {
		const char *argv[] = {"pkexec", STOPPER, NULL};
		g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
		return FALSE;
	}
	return r != GTK_RESPONSE_ACCEPT;      /* Escape: stay open */
}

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

static void activate(GtkApplication *app, gpointer u)
{
	(void)u;
	if (win) {
		gtk_window_present(GTK_WINDOW(win));
		return;
	}
	g4_colour_fallback();
	find_machine();
	win = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(win), "Help Improve G4 Linux");
	gtk_window_set_role(GTK_WINDOW(win), "g4-help");
	gtk_window_set_icon_name(GTK_WINDOW(win), "help-browser");
	gtk_window_set_position(GTK_WINDOW(win), GTK_WIN_POS_CENTER);
	gtk_window_set_resizable(GTK_WINDOW(win), FALSE);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_close), NULL);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_container_set_border_width(GTK_CONTAINER(box), 18);
	gtk_container_add(GTK_CONTAINER(win), box);

	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16), *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_box_pack_start(GTK_BOX(head), machine_picture(88), FALSE, FALSE, 0);
	GtkWidget *title = gtk_label_new(NULL), *which = gtk_label_new(NULL);
	markup(title, "<span size='17000' weight='600'>Help Improve G4 Linux</span>");
	markup(which, "%s, %s", machine_name, machine_detail);
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_label_set_xalign(GTK_LABEL(which), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(which), "dim-label");
	gtk_box_pack_start(GTK_BOX(words), title, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), which, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), wrapped("G4 Linux is being tuned for every G4 laptop, one model at a time. "
		"Yours can help: send a report of how it runs, or let the G4 Linux team work on it with you."), FALSE, FALSE, 6);
	gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(head), words, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);

	GtkWidget *r = section(box, "Send a Report");
	gtk_box_pack_start(GTK_BOX(r), wrapped("A few quick checks, then a report of this Mac's hardware, drivers and "
		"error messages. It leaves out your name, files, passwords and network names."), FALSE, FALSE, 0);
	GtkWidget *rrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	report_result = gtk_label_new(NULL);
	gtk_label_set_line_wrap(GTK_LABEL(report_result), TRUE);
	gtk_label_set_xalign(GTK_LABEL(report_result), 0);
	report_button = gtk_button_new_with_label("Check and Send…");
	g_signal_connect(report_button, "clicked", G_CALLBACK(on_report), NULL);
	gtk_box_pack_start(GTK_BOX(rrow), report_result, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(rrow), report_button, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(r), rrow, FALSE, FALSE, 0);

	GtkWidget *s = section(box, "Work With the G4 Linux Team");
	GtkWidget *srow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	dot = gtk_drawing_area_new();
	gtk_widget_set_size_request(dot, 14, 14);
	gtk_widget_set_valign(dot, GTK_ALIGN_CENTER);
	g_signal_connect(dot, "draw", G_CALLBACK(on_dot_draw), NULL);
	status_title = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(status_title), 0);
	gtk_box_pack_start(GTK_BOX(srow), dot, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(srow), status_title, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(s), srow, FALSE, FALSE, 0);
	status_detail = wrapped("");
	gtk_box_pack_start(GTK_BOX(s), status_detail, FALSE, FALSE, 0);
	running_label = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(running_label), 0);
	gtk_label_set_ellipsize(GTK_LABEL(running_label), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(running_label), 70);
	gtk_box_pack_start(GTK_BOX(s), running_label, FALSE, FALSE, 0);

	/* What the team found and fixed, and everything they ran: two tabs, in a fixed
	 * space that fits the 12-inch's 768 lines. */
	views = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(views), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
	switcher = gtk_stack_switcher_new();
	gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(switcher), GTK_STACK(views));
	gtk_widget_set_halign(switcher, GTK_ALIGN_CENTER);
	notes_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
	gtk_container_set_border_width(GTK_CONTAINER(notes_box), 8);
	notes_page = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(notes_page), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(notes_page), GTK_SHADOW_IN);
	gtk_container_add(GTK_CONTAINER(notes_page), notes_box);
	gtk_stack_add_titled(GTK_STACK(views), notes_page, "found", "Found and Fixed");
	log_view = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(log_view), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(log_view), FALSE);
	gtk_text_view_set_monospace(GTK_TEXT_VIEW(log_view), TRUE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(log_view), GTK_WRAP_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(log_view), 6);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(log_view), 4);
	log_page = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(log_page), GTK_SHADOW_IN);
	gtk_container_add(GTK_CONTAINER(log_page), log_view);
	gtk_stack_add_titled(GTK_STACK(views), log_page, "log", "Everything Run");
	gtk_widget_set_size_request(views, -1, 150);
	gtk_box_pack_start(GTK_BOX(s), switcher, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(s), views, FALSE, FALSE, 0);

	GtkWidget *brow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	start_button = gtk_button_new_with_label("Start a Help Session…");
	stop_button = gtk_button_new_with_label("Stop Session");
	gtk_style_context_add_class(gtk_widget_get_style_context(stop_button), "destructive-action");
	g_signal_connect(start_button, "clicked", G_CALLBACK(on_start), NULL);
	g_signal_connect(stop_button, "clicked", G_CALLBACK(on_stop), NULL);
	gtk_box_pack_end(GTK_BOX(brow), start_button, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(brow), stop_button, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(s), brow, FALSE, FALSE, 0);

	gtk_widget_set_size_request(box, 560, -1);
	gtk_widget_show_all(win);
	gtk_widget_hide(report_result);
	refresh(NULL);
	g_timeout_add_seconds(1, refresh, GINT_TO_POINTER(1));     /* 1: skip if nothing changed */
}

int main(int argc, char **argv)
{
	GtkApplication *app = gtk_application_new("org.g4linux.Help", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
