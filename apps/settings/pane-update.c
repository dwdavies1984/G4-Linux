/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Software Update, as Catalina's: G4 Linux's gear on the left, with the release this is;
 * on the right, whether the Mac is up to date ("Your Mac is up to date — G4 Linux
 * 2026.12.5", and when it last looked), or the update there is, its notes and Update Now;
 * while it updates, how far it has got. Along the bottom, "Automatically keep my Mac up
 * to date", and Advanced… (check now, the log, the menu bar's own Software Update window).
 *
 * It drives g4-update, as the menu bar's window does: `g4-update --status` to look (as the
 * person: a [Status] key file, and exit 0, an update; 1, up to date or only a new install;
 * 2, offline; 3, not signed), and `pkexec g4-update --yes` to update, reading what it says
 * as it goes.
 *
 * A year's release (27 to 28: status restart=1) goes in two steps, as the Mac does it:
 * Upgrade Now downloads and checks everything as the Mac runs (g4-major prepare), then
 * Restart and Install restarts into the installation, with the previous system kept
 * aside. After it, for a while, Advanced… can put the previous system back. A newer
 * release this Mac can't take in place (2026.12.x to 27) is shown with its download page.
 * "Automatically" is AUTO_UPDATE= in /etc/g4linux/update.conf (the helper's auto-update
 * task), which /etc/cron.daily/g4-auto-update reads.
 *
 * What it last found is kept in ~/.cache/g4linux/software-update ([Check] checked=,
 * state=, says=, notes=): the App Store's Updates reads it too. */
#define _GNU_SOURCE
#include "settings.h"

#include <string.h>
#include <time.h>

enum { S_UNKNOWN, S_CHECKING, S_CURRENT, S_AVAILABLE, S_OFFLINE, S_UNSIGNED, S_ERROR, S_UPDATING, S_DONE, S_FAILED,
       S_MAJOR, S_PREPARING, S_READY, S_NEWINSTALL, S_RESTORING };
/* (As the App Store reads them: a year's release is "available" too.) */
static const char *const STATE_NAME[] = {"unknown", "checking", "current", "available", "offline", "unsigned", "error",
					 "updating", "current", "failed", "available", "updating", "available", "current",
					 "current"};

static struct {
	GtkWidget *release, *title, *detail, *notes, *bar, *line, *button, *restart, *auto_check, *spinner, *live_note;
	GtkWidget *about, *cancel, *restore_item;
	int state;
	/* What g4-update --status said. */
	char *name, *install_name, *install_url, *major_stage, *major_name, *previous, *kernel_fallback;
	gint64 previous_until, download;
	int minutes;
	char *says, *notes_text, *last_line;
	gint64 checked;                 /* when it last looked (seconds since 1970), 0: never */
	GSubprocess *proc;              /* the check, or the update */
	GDataInputStream *out;
	double fraction;
	guint pulse;
	gboolean restart_needed, filling;
	gboolean exited, eof;           /* the update: finished, and all it said read */
	int code;                       /* ...and how it finished */
} su;

static void show_state(void);
static void check_now(void);

/* ---- What this is ---- */

static char *os_release(const char *key)
{
	g_autofree char *f = sys_path("/etc/os-release"), *text = NULL;
	if (!g_file_get_contents(f, &text, NULL, NULL))
		return NULL;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	g_autofree char *want = g_strconcat(key, "=", NULL);
	for (char **l = lines; *l; l++)
		if (g_str_has_prefix(*l, want)) {
			char *v = g_strstrip(g_strdup(*l + strlen(want)));
			char *u = g_shell_unquote(v, NULL);       /* (unquoted, as the shell reads it) */
			g_free(v);
			return u;
		}
	return NULL;
}

/* "G4 Linux 27", "G4 Linux 2026.12.5": the name and version as people see it (VERSION;
 * VERSION_ID 2027 is 27), for "Your Mac is up to date — ...". */
static char *this_release(void)
{
	g_autofree char *name = os_release("NAME"), *version = os_release("VERSION");
	if (!version || !*version) {
		g_free(version);
		version = os_release("VERSION_ID");
	}
	if (version && *version)
		return g_strdup_printf("%s %s", name && *name ? name : "G4 Linux", version);
	char *pretty = os_release("PRETTY_NAME");
	return pretty ? pretty : g_strdup("G4 Linux");
}

static void on_fetch_info(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autofree char *out = NULL;
	if (g_subprocess_communicate_utf8_finish(G_SUBPROCESS(o), res, &out, NULL, NULL) &&
	    g_subprocess_get_successful(G_SUBPROCESS(o)) && out && *g_strstrip(out) && su.release)
		gtk_label_set_text(GTK_LABEL(su.release), out);
}

/* The left column's words: "G4 Linux 2026.12.5, update 2" (fetch-info), else os-release's. */
static void read_release(void)
{
	g_autofree char *pretty = os_release("PRETTY_NAME");
	gtk_label_set_text(GTK_LABEL(su.release), pretty ? pretty : "G4 Linux");
	g_autofree char *fetch = sys_path("/usr/libexec/g4linux/fetch-info");
	if (!g_file_test(fetch, G_FILE_TEST_IS_EXECUTABLE))
		return;
	GSubprocess *p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL, fetch,
					  "system", NULL);
	if (p) {
		g_subprocess_communicate_utf8_async(p, NULL, NULL, on_fetch_info, NULL);
		g_object_unref(p);
	}
}

/* ---- What it last found ---- */

static char *state_file(void)
{
	return g_build_filename(g_get_user_cache_dir(), "g4linux", "software-update", NULL);
}

static void load_found(void)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = state_file();
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return;
	su.checked = g_key_file_get_int64(k, "Check", "checked", NULL);
	g_autofree char *state = g_key_file_get_string(k, "Check", "state", NULL);
	g_free(su.says);
	g_free(su.notes_text);
	su.says = g_key_file_get_string(k, "Check", "says", NULL);
	su.notes_text = g_key_file_get_string(k, "Check", "notes", NULL);
	su.state = S_UNKNOWN;
	for (int i = S_CURRENT; i <= S_ERROR; i++)
		if (state && !strcmp(state, STATE_NAME[i]))
			su.state = i;
}

static void save_found(void)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_set_int64(k, "Check", "checked", su.checked);
	g_key_file_set_string(k, "Check", "state", STATE_NAME[su.state]);
	g_key_file_set_string(k, "Check", "says", su.says ? su.says : "");
	g_key_file_set_string(k, "Check", "notes", su.notes_text ? su.notes_text : "");
	g_autofree char *f = state_file(), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0700);
	g_key_file_save_to_file(k, f, NULL);
}

/* "Today at 10:47", "Yesterday at 9:05", "12 December at 18:30". */
static char *when(gint64 t)
{
	g_autoptr(GDateTime) then = g_date_time_new_from_unix_local(t);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree char *hour = g_date_time_format(then, "%-l:%M %p");
	int days = g_date_time_get_day_of_year(now) - g_date_time_get_day_of_year(then) +
		   365 * (g_date_time_get_year(now) - g_date_time_get_year(then));
	if (days == 0)
		return g_strdup_printf("Today at %s", g_strstrip(hour));
	if (days == 1)
		return g_strdup_printf("Yesterday at %s", g_strstrip(hour));
	g_autofree char *day = g_date_time_format(then, "%-d %B");
	return g_strdup_printf("%s at %s", day, g_strstrip(hour));
}

/* ---- Looking ---- */

static char *status_str(GKeyFile *k, const char *key)
{
	char *v = g_key_file_get_string(k, "Status", key, NULL);
	if (v && !*v)
		g_clear_pointer(&v, g_free);
	return v;
}

/* g4-update --status's answer: how far a year's release has got on this Mac, and with
 * `all`, the newest release too. */
static void read_status(const char *out, int code, gboolean all)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!out || !g_key_file_load_from_data(k, out, -1, G_KEY_FILE_NONE, NULL)) {
		if (all)
			su.state = code == 2 ? S_OFFLINE : code == 3 ? S_UNSIGNED : S_ERROR;
		return;
	}
	g_free(su.major_stage);
	g_free(su.previous);
	g_free(su.kernel_fallback);
	su.major_stage = status_str(k, "major_stage");
	su.previous = status_str(k, "major_previous");
	su.kernel_fallback = status_str(k, "major_kernel_fallback");
	su.previous_until = g_key_file_get_int64(k, "Status", "major_previous_until", NULL);
	su.minutes = g_key_file_get_integer(k, "Status", "major_minutes", NULL);
	char *mname = status_str(k, "major_name");
	if (mname) {
		g_free(su.major_name);
		su.major_name = mname;
	}
	if (all) {
		g_autofree char *state = status_str(k, "state");
		g_free(su.name);
		g_free(su.install_name);
		g_free(su.install_url);
		g_free(su.says);
		g_free(su.notes_text);
		su.name = status_str(k, "name");
		su.install_name = status_str(k, "install_name");
		su.install_url = status_str(k, "install_url");
		su.notes_text = status_str(k, "notes");
		su.download = g_key_file_get_int64(k, "Status", "download", NULL);
		gboolean restart = g_key_file_get_integer(k, "Status", "restart", NULL) == 1;
		g_autofree char *kind = status_str(k, "kind");
		g_autofree char *shown = status_str(k, "shown");
		g_autofree char *rev = status_str(k, "revision");
		if (!g_strcmp0(state, "available")) {
			su.state = restart ? S_MAJOR : S_AVAILABLE;
			su.says = !g_strcmp0(kind, "packages")
				? g_strdup_printf("G4 Linux %s update %s is available: updated packages.", shown ? shown : "", rev ? rev : "")
				: g_strdup_printf("%s is available.", su.name ? su.name : "A new release of G4 Linux");
		} else if (!g_strcmp0(state, "new-install")) {
			su.state = S_NEWINSTALL;
			su.says = g_strdup_printf("%s is available as a new install.", su.install_name ? su.install_name : "A new G4 Linux");
		} else {
			su.state = !g_strcmp0(state, "current") ? S_CURRENT : !g_strcmp0(state, "offline") ? S_OFFLINE
				 : !g_strcmp0(state, "unsigned") ? S_UNSIGNED : S_ERROR;
			su.says = g_strdup(su.state == S_ERROR ? "Software Update couldn't read the newest release." : "");
		}
	}
	/* How far a year's release has got on this Mac comes first. */
	if (!g_strcmp0(su.major_stage, "ready"))
		su.state = S_READY;
	else if (!g_strcmp0(su.major_stage, "restore"))
		su.state = S_RESTORING;
	else if ((su.state == S_READY || su.state == S_RESTORING) && !all)
		su.state = S_UNKNOWN;       /* (no longer: look again) */
}

static void on_checked(GObject *o, GAsyncResult *res, gpointer u)
{
	gboolean all = GPOINTER_TO_INT(u);
	GSubprocess *p = G_SUBPROCESS(o);
	g_autofree char *out = NULL, *err = NULL;
	gboolean ran = g_subprocess_communicate_utf8_finish(p, res, &out, &err, NULL);
	g_clear_object(&su.proc);
	int code = ran && g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : -1;
	read_status(out, code, all);
	if (all) {
		su.checked = time(NULL);
		save_found();
	} else if (su.state == S_UNKNOWN) {
		check_now();
		return;
	}
	show_state();
}

static void check_now(void)
{
	if (su.proc || live_cd())
		return;
	g_autoptr(GError) e = NULL;
	su.proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e, "g4-update",
				   "--status", NULL);
	if (!su.proc) {
		su.state = S_ERROR;
		g_free(su.says);
		su.says = g_strdup("Software Update (g4-update) isn't installed.");
		show_state();
		return;
	}
	su.state = S_CHECKING;
	g_subprocess_communicate_utf8_async(su.proc, NULL, NULL, on_checked, GINT_TO_POINTER(TRUE));
	show_state();
}

/* Only how far a year's release has got on this Mac (no network): as the pane shows. */
static void look_locally(void)
{
	if (su.proc || live_cd())
		return;
	su.proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL, "g4-update",
				   "--status", "--local", NULL);
	if (su.proc)
		g_subprocess_communicate_utf8_async(su.proc, NULL, NULL, on_checked, GINT_TO_POINTER(FALSE));
}

/* ---- Updating ---- */

/* g4-update's and emerge's lines, as a person would say them, and how far along each
 * says it is (*frac: a step of settings, then each package fetched, unpacked, installed). */
static char *progress_of(const char *line, double *frac)
{
	g_autofree char *l = g_strstrip(g_strdup(line));
	int n, of;
	char what[256];
	if (g_str_has_prefix(l, "Fetching the package settings")) {
		*frac = .03;
		return g_strdup("Getting the release's settings…");
	}
	/* A year's release, downloaded and checked (g4-major prepare). */
	if (g_str_has_prefix(l, "Working out what changes")) {
		*frac = .06;
		return g_strdup("Working out what changes…");
	}
	if (sscanf(l, "Downloading %d packages", &of) == 1) {
		*frac = .08;
		return g_strdup_printf("Downloading %d packages…", of);
	}
	if (sscanf(l, ">>> Fetching (%d of %d)", &n, &of) == 2 || sscanf(l, ">>> Fetching binary (%d of %d)", &n, &of) == 2) {
		if (of > 0)
			*frac = .08 + .8 * n / of;
		return g_strdup_printf("Downloading %d of %d…", n, of);
	}
	if (g_str_has_prefix(l, "Checking the packages' signatures")) {
		*frac = .9;
		return g_strdup("Checking every package's signature…");
	}
	if (g_str_has_prefix(l, "Checking the space on the disk")) {
		*frac = .96;
		return g_strdup("Checking the space on the disk…");
	}
	if (g_str_has_prefix(l, "Restart to finish: ")) {
		*frac = 1;
		g_free(su.major_name);
		su.major_name = g_strdup(l + strlen("Restart to finish: "));
		g_free(su.major_stage);
		su.major_stage = g_strdup("ready");
		return g_strdup("Ready to install.");
	}
	if (g_str_has_prefix(l, "Updating (")) {
		*frac = .08;
		return g_strdup("Working out what has changed…");
	}
	gboolean emerging = sscanf(l, ">>> Emerging binary (%d of %d) %255s", &n, &of, what) == 3;
	if (emerging || sscanf(l, ">>> Installing (%d of %d) %255s", &n, &of, what) == 3) {
		if (of > 0)
			*frac = .08 + .9 * (n - 1 + (emerging ? .4 : .8)) / of;
		char *colon = strstr(what, "::");
		if (colon)
			*colon = 0;
		char *name = strchr(what, '/') ? strchr(what, '/') + 1 : what;
		for (char *d = name; (d = strchr(d, '-')); d++)     /* without its version */
			if (g_ascii_isdigit(d[1])) {
				*d = 0;
				break;
			}
		return g_strdup_printf("Installing %d of %d: %s", n, of, name);
	}
	if (sscanf(l, ">>> Completed (%d of %d)", &n, &of) == 2) {
		if (of > 0)
			*frac = .08 + .9 * n / of;
		return NULL;
	}
	if (g_str_has_prefix(l, "G4 Linux is now ")) {
		*frac = 1;
		return g_strdup("Finishing…");
	}
	if (g_str_has_prefix(l, "A new kernel")) {
		su.restart_needed = TRUE;
		return NULL;
	}
	if (g_str_has_prefix(l, "Software Update: "))
		return g_strdup(l + strlen("Software Update: "));
	return NULL;
}

static gboolean on_pulse(gpointer u)
{
	(void)u;
	if (su.state != S_UPDATING || su.fraction >= 0) {
		su.pulse = 0;
		return G_SOURCE_REMOVE;
	}
	gtk_progress_bar_pulse(GTK_PROGRESS_BAR(su.bar));
	return G_SOURCE_CONTINUE;
}

static void update_finished(void);

static void on_update_line(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autofree char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(o), res, NULL, NULL);
	if (!line) {
		su.eof = TRUE;
		update_finished();
		return;
	}
	g_autofree char *plain = g_strstrip(g_strdup(line));
	if (*plain) {
		g_free(su.last_line);
		su.last_line = g_strdup(plain);
	}
	double f = -1;
	g_autofree char *said = progress_of(line, &f);
	if (f > su.fraction)
		su.fraction = f;
	if (said)
		gtk_label_set_text(GTK_LABEL(su.line), said);
	if (su.fraction >= 0)
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(su.bar), MIN(su.fraction, 1));
	if (su.out)
		g_data_input_stream_read_line_async(su.out, G_PRIORITY_DEFAULT, NULL, on_update_line, NULL);
}

static void on_updated(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)u;
	GSubprocess *p = G_SUBPROCESS(o);
	g_subprocess_wait_finish(p, res, NULL);
	su.code = g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : -1;
	su.exited = TRUE;
	update_finished();
}

/* Once it has finished and everything it said has been read (its last lines say whether a
 * restart is needed, and can come after it has gone). */
static void update_finished(void)
{
	if (!su.exited || !su.eof)
		return;
	int code = su.code;
	g_clear_object(&su.out);
	g_clear_object(&su.proc);
	if (code == 0 && !g_strcmp0(su.major_stage, "ready")) {
		/* A year's release, downloaded and checked: ready to install at a restart. */
		su.state = S_READY;
		su.checked = time(NULL);
		save_found();
		look_locally();
	} else if (code == 0) {
		/* Kept as up to date; shown as just updated. */
		su.checked = time(NULL);
		g_free(su.says);
		g_free(su.notes_text);
		su.says = g_strdup("Updated just now.");
		su.notes_text = g_strdup("");
		su.state = S_CURRENT;
		save_found();
		su.state = S_DONE;
		read_release();
	} else if (code == 126 || code == 127) {
		/* (the password wasn't given: as it was) */
		su.state = su.state == S_PREPARING ? S_MAJOR : S_AVAILABLE;
	} else {
		su.state = S_FAILED;
	}
	show_state();
}

static void update_now(void)
{
	if (su.proc)
		return;
	g_autoptr(GError) e = NULL;
	su.proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, &e, "pkexec",
				   "/usr/bin/g4-update", "--yes", NULL);
	if (!su.proc) {
		message("Software Update couldn't start.", e ? e->message : NULL);
		return;
	}
	su.state = su.state == S_MAJOR ? S_PREPARING : S_UPDATING;
	su.fraction = -1;
	su.restart_needed = FALSE;
	su.exited = su.eof = FALSE;
	g_clear_pointer(&su.last_line, g_free);
	gtk_label_set_text(GTK_LABEL(su.line), "Starting…");
	su.out = g_data_input_stream_new(g_subprocess_get_stdout_pipe(su.proc));
	g_data_input_stream_read_line_async(su.out, G_PRIORITY_DEFAULT, NULL, on_update_line, NULL);
	g_subprocess_wait_async(su.proc, NULL, on_updated, NULL);
	show_state();
}

static void restart_now(void)
{
	const char *argv[] = {"loginctl", "reboot", NULL};
	spawn(argv);
}

static void on_restore_asked(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	if (!ok) {
		if (error)
			message("The previous system couldn't be put back.", error);
		return;
	}
	su.state = S_RESTORING;
	g_free(su.major_stage);
	su.major_stage = g_strdup("restore");
	show_state();
}

static void on_cancelled(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	if (!ok && error)
		message("The update couldn't be cancelled.", error);
	g_clear_pointer(&su.major_stage, g_free);
	su.state = S_UNKNOWN;
	check_now();
}

static void on_cancel(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (!confirm("Cancel this update?", "What was downloaded is kept for now, so starting again is quicker.",
		     "Cancel Update"))
		return;
	const char *argv[] = {"/usr/bin/g4-update", "--cancel", NULL};
	run_privileged(argv, NULL, on_cancelled, NULL);
}

static void open_page(const char *url)
{
	const char *argv[] = {"xdg-open", url, NULL};
	spawn(argv);
}

static void on_button(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	switch (su.state) {
	case S_AVAILABLE:
	case S_FAILED:
	case S_MAJOR:
		update_now();
		break;
	case S_READY: {
		g_autofree char *title = g_strdup_printf("Restart and install %s?", su.major_name ? su.major_name : "the update");
		g_autofree char *detail = g_strdup_printf(
			"It takes about %d minutes, and your Mac restarts twice on the way: keep it plugged in. "
			"Unsaved work in open apps may be lost.", su.minutes > 0 ? su.minutes : 60);
		if (confirm(title, detail, "Restart and Install"))
			restart_now();
		break;
	}
	case S_RESTORING:
		if (confirm("Restart now?", "The previous system is put back as your Mac starts. Your files stay as they are.",
			    "Restart"))
			restart_now();
		break;
	case S_NEWINSTALL:
		open_page(su.install_url ? su.install_url : "https://g4linux.com/#download");
		break;
	default:
		check_now();
	}
}

static void on_restore_item(GtkButton *b, gpointer pop)
{
	(void)b;
	gtk_popover_popdown(GTK_POPOVER(pop));
	g_autofree char *title = g_strdup_printf("Put back %s?", su.previous ? su.previous : "the previous system");
	if (!confirm(title, "It comes back as your Mac restarts. Your files stay as they are; programs you installed "
		     "since the update will need installing again.", "Put Back"))
		return;
	const char *argv[] = {"/usr/bin/g4-update", "--restore-previous", NULL};
	run_privileged(argv, NULL, on_restore_asked, NULL);
}

static void on_restart(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (confirm("Restart now?", "The new kernel starts when this Mac starts again. Unsaved work in open apps "
		    "may be lost.", "Restart"))
		restart_now();
}

/* ---- Automatically ---- */

static gboolean auto_on(void)
{
	g_autofree char *f = sys_path("/etc/g4linux/update.conf"), *text = NULL;
	if (!g_file_get_contents(f, &text, NULL, NULL))
		return FALSE;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	gboolean on = FALSE;
	for (char **l = lines; *l; l++)
		if (g_str_has_prefix(g_strstrip(*l), "AUTO_UPDATE="))
			on = !strcmp(*l + strlen("AUTO_UPDATE="), "yes");
	return on;
}

static void auto_fill(void)
{
	su.filling = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(su.auto_check), auto_on());
	su.filling = FALSE;
}

static void on_auto_done(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	if (!ok && error)
		message("Software Update's setting couldn't be changed.", error);
	auto_fill();          /* (as the file says now, either way) */
}

static void on_auto(GtkToggleButton *t, gpointer u)
{
	(void)u;
	if (su.filling)
		return;
	const char *args[] = {"auto-update", gtk_toggle_button_get_active(t) ? "on" : "off", NULL};
	run_helper(args, NULL, on_auto_done, NULL);
}

/* ---- Advanced ---- */

static void on_check_item(GtkButton *b, gpointer pop)
{
	(void)b;
	gtk_popover_popdown(GTK_POPOVER(pop));
	check_now();
}

static void on_log_item(GtkButton *b, gpointer pop)
{
	(void)b;
	gtk_popover_popdown(GTK_POPOVER(pop));
	const char *argv[] = {"g4-text", "/var/log/g4-update.log", NULL};
	spawn(argv);
}

static void on_window_item(GtkButton *b, gpointer pop)
{
	(void)b;
	gtk_popover_popdown(GTK_POPOVER(pop));
	shell_open("update");
}

static void on_about(GtkButton *b, gpointer u) { (void)b; (void)u; shell_open("about"); }

static GtkWidget *popover_item(GtkWidget *box, const char *label, GCallback cb, GtkWidget *pop)
{
	GtkWidget *b = gtk_model_button_new();
	g_object_set(b, "text", label, NULL);
	g_signal_connect(b, "clicked", cb, pop);
	gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
	return b;
}

/* ---- Showing it ---- */

static void show_state(void)
{
	if (!su.title)
		return;
	g_autofree char *release = this_release();
	g_autofree char *checked = su.checked ? when(su.checked) : NULL;
	g_autofree char *title = NULL, *detail = NULL;
	const char *button = NULL, *notes = NULL;
	gboolean bar = FALSE, spin = FALSE;
	switch (su.state) {
	case S_CHECKING:
		title = g_strdup("Checking for updates…");
		spin = TRUE;
		break;
	case S_AVAILABLE:
		title = g_strdup("An update is available for your Mac");
		detail = g_strdup(su.says && *su.says ? su.says : "");
		notes = su.notes_text;
		button = "Update Now";
		break;
	case S_OFFLINE:
		title = g_strdup("Software Update couldn't reach G4 Linux's releases");
		detail = g_strdup("Is this Mac online?");
		button = "Check Again";
		break;
	case S_UNSIGNED:
		title = g_strdup("The newest release isn't signed with G4 Linux's key");
		detail = g_strdup("Software Update only installs releases signed by G4 Linux, so it left this one alone.");
		button = "Check Again";
		break;
	case S_ERROR:
		title = g_strdup("Software Update couldn't check for updates");
		detail = g_strdup(su.says && *su.says ? su.says : "");
		button = "Check Again";
		break;
	case S_UPDATING:
		title = g_strdup("Updating your Mac…");
		bar = TRUE;
		break;
	case S_MAJOR: {
		title = g_strdup_printf("%s is available", su.name ? su.name : "A new release of G4 Linux");
		g_autofree char *size = su.download > 0 ? g_format_size(su.download) : NULL;
		detail = g_strdup_printf("It downloads now%s%s%s, then installs as your Mac restarts, which can take about an "
					 "hour on a G4. Your files stay as they are, and the previous system is kept so you "
					 "can go back to it.", size ? " (" : "", size ? size : "", size ? ")" : "");
		notes = su.notes_text;
		button = "Upgrade Now";
		break;
	}
	case S_PREPARING:
		title = g_strdup_printf("Downloading %s…", su.name ? su.name : "the update");
		bar = TRUE;
		break;
	case S_READY:
		title = g_strdup_printf("%s is ready to install", su.major_name ? su.major_name : "The update");
		detail = g_strdup_printf("Restart to install it: about %d minutes, and your Mac restarts twice on the way. "
					 "Your files stay as they are, and the previous system is kept so you can go back "
					 "to it.", su.minutes > 0 ? su.minutes : 60);
		button = "Restart and Install";
		break;
	case S_RESTORING:
		title = g_strdup_printf("%s comes back when your Mac restarts", su.previous ? su.previous : "The previous system");
		detail = g_strdup("Your files stay as they are.");
		button = "Restart…";
		break;
	case S_NEWINSTALL:
		title = g_strdup_printf("%s is available as a new install", su.install_name ? su.install_name : "A new G4 Linux");
		detail = g_strdup_printf("Software Update can't bring %s to it in place. Install it from its disc, after "
					 "copying your files somewhere safe: installing from the disc replaces this system.",
					 release);
		button = "Get It…";
		break;
	case S_DONE:
		title = g_strdup_printf("Your Mac is up to date — %s", release);
		detail = g_strdup(su.restart_needed ? "Updated just now. A new kernel is installed: restart to start it."
						    : "Updated just now.");
		break;
	case S_FAILED:
		title = g_strdup("The update didn't finish");
		detail = g_strdup_printf("%s What was done is kept: try again to finish.",
					 su.last_line ? su.last_line : "It stopped.");
		button = "Try Again";
		break;
	case S_CURRENT:
		title = g_strdup_printf("Your Mac is up to date — %s", release);
		detail = checked ? g_strdup_printf("Last checked: %s", checked) : NULL;
		break;
	default:
		title = g_strdup(release);
		detail = g_strdup("Software Update hasn't looked for updates yet.");
		button = "Check Now";
		break;
	}
	/* What a year's release did, and can still undo. */
	GString *more = g_string_new(detail ? detail : "");
	if (!g_strcmp0(su.major_stage, "rolled-back") && su.state != S_READY && su.state != S_PREPARING)
		g_string_append_printf(more, "%sThe last update didn't finish on this Mac, so it was put back as it was. "
				       "Nothing of yours was changed.", more->len ? "\n\n" : "");
	if (su.kernel_fallback && (su.state == S_CURRENT || su.state == S_DONE))
		g_string_append_printf(more, "%sThe new kernel didn't start properly on this Mac, so it uses the one it "
				       "had before (%s).", more->len ? "\n\n" : "", su.kernel_fallback);
	gboolean can_restore = !g_strcmp0(su.major_stage, "confirmed") && su.previous && su.previous_until > time(NULL);
	if (can_restore && (su.state == S_CURRENT || su.state == S_DONE)) {
		g_autoptr(GDateTime) until = g_date_time_new_from_unix_local(su.previous_until);
		g_autofree char *day = g_date_time_format(until, "%-d %B");
		g_string_append_printf(more, "%s%s can be put back until %s (Advanced…).", more->len ? "\n\n" : "",
				       su.previous, day);
	}
	if (su.install_name && su.state == S_AVAILABLE)
		g_string_append_printf(more, "%s%s is also available, as a new install.", more->len ? "\n\n" : "",
				       su.install_name);
	g_free(detail);
	detail = g_string_free(more, FALSE);
	if (su.restore_item)
		gtk_widget_set_visible(su.restore_item, can_restore);
	if (su.cancel)
		gtk_widget_set_visible(su.cancel, su.state == S_READY);
	if (live_cd()) {
		g_free(title);
		g_free(detail);
		title = g_strdup_printf("This is %s, running from the disc", release);
		detail = NULL;
		button = NULL;
		notes = NULL;
	}
	gtk_label_set_text(GTK_LABEL(su.title), title);
	gtk_label_set_text(GTK_LABEL(su.detail), detail ? detail : "");
	gtk_widget_set_visible(su.detail, detail && *detail);
	gtk_label_set_text(GTK_LABEL(su.notes), notes ? notes : "");
	gtk_widget_set_visible(su.notes, notes && *notes);
	gtk_widget_set_visible(su.bar, bar);
	gtk_widget_set_visible(su.line, bar);
	gtk_widget_set_visible(su.spinner, spin);
	if (spin)
		gtk_spinner_start(GTK_SPINNER(su.spinner));
	else
		gtk_spinner_stop(GTK_SPINNER(su.spinner));
	gtk_widget_set_visible(su.button, button != NULL);
	if (button)
		gtk_button_set_label(GTK_BUTTON(su.button), button);
	gtk_widget_set_visible(su.restart, su.state == S_DONE && su.restart_needed);
	if (bar && su.fraction < 0 && !su.pulse)
		su.pulse = g_timeout_add(150, on_pulse, NULL);
	gtk_widget_set_sensitive(su.auto_check, !live_cd());
	gtk_widget_set_visible(su.live_note, live_cd());
	settings_fit();
}

void update_shown(void)
{
	read_release();
	auto_fill();
	if (su.state != S_UPDATING && su.state != S_PREPARING && su.state != S_CHECKING && su.state != S_DONE) {
		load_found();
		/* Not looked for an hour (or never): look now; else only at this Mac's own stage. */
		if (!live_cd() && (!su.checked || time(NULL) - su.checked > 3600 || su.state == S_UNKNOWN))
			check_now();
		else
			look_locally();
	}
	show_state();
}

static const char *CSS =
	".g4su-side { border-right: 1px solid alpha(@g4_text, .12); padding: 22px 18px; }"
	".g4su-name { font-size: 15px; font-weight: 600; }"
	".g4su-release { font-size: 12px; }"
	".g4su-title { font-size: 15px; font-weight: 600; }"
	".g4su-main { padding: 26px 24px 8px 26px; }"
	".g4su-foot { padding: 10px 18px 16px 26px; }"
	".g4su-link { padding: 0; min-height: 0; border: none; background: none; box-shadow: none; color: @g4_accent; }";

GtkWidget *update_build(void)
{
	GtkCssProvider *p = gtk_css_provider_new();
	gtk_css_provider_load_from_data(p, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(p);

	GtkWidget *page = page_new();
	GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_size_request(frame, -1, 260);
	gtk_box_pack_start(GTK_BOX(page), frame, TRUE, TRUE, 0);

	/* The left: the gear, its name, this release, About This Mac. */
	GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(side), "g4su-side");
	gtk_widget_set_size_request(side, 210, -1);
	/* (g4-update's own gear comes with the Mac Look; else the theme's.) */
	GtkWidget *icon = gtk_image_new_from_icon_name(
		gtk_icon_theme_has_icon(gtk_icon_theme_get_default(), "g4-update") ? "g4-update" : "system-software-update",
		GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(icon), 128);
	gtk_box_pack_start(GTK_BOX(side), icon, FALSE, FALSE, 0);
	GtkWidget *name = gtk_label_new("Software Update");
	gtk_style_context_add_class(gtk_widget_get_style_context(name), "g4su-name");
	gtk_box_pack_start(GTK_BOX(side), name, FALSE, FALSE, 4);
	su.release = gtk_label_new("");
	gtk_label_set_justify(GTK_LABEL(su.release), GTK_JUSTIFY_CENTER);
	gtk_label_set_line_wrap(GTK_LABEL(su.release), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(su.release), 24);
	gtk_label_set_selectable(GTK_LABEL(su.release), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(su.release), "g4su-release");
	gtk_box_pack_start(GTK_BOX(side), su.release, FALSE, FALSE, 0);
	su.about = gtk_button_new_with_label("About This Mac…");
	gtk_style_context_add_class(gtk_widget_get_style_context(su.about), "g4su-link");
	gtk_widget_set_halign(su.about, GTK_ALIGN_CENTER);
	g_signal_connect(su.about, "clicked", G_CALLBACK(on_about), NULL);
	gtk_box_pack_start(GTK_BOX(side), su.about, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(frame), side, FALSE, FALSE, 0);

	/* The right: what it found, then the bottom row. */
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(body), "g4su-main");
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	su.title = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(su.title), 0);
	gtk_label_set_line_wrap(GTK_LABEL(su.title), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(su.title), 44);
	gtk_style_context_add_class(gtk_widget_get_style_context(su.title), "g4su-title");
	su.spinner = gtk_spinner_new();
	gtk_widget_set_no_show_all(su.spinner, TRUE);
	gtk_box_pack_start(GTK_BOX(top), su.spinner, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), su.title, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(body), top, FALSE, FALSE, 0);
	su.detail = note_new("");
	gtk_label_set_max_width_chars(GTK_LABEL(su.detail), 52);
	gtk_widget_set_no_show_all(su.detail, TRUE);
	gtk_box_pack_start(GTK_BOX(body), su.detail, FALSE, FALSE, 0);
	su.notes = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(su.notes), 0);
	gtk_label_set_line_wrap(GTK_LABEL(su.notes), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(su.notes), 52);
	gtk_widget_set_no_show_all(su.notes, TRUE);
	gtk_widget_set_margin_top(su.notes, 6);
	gtk_box_pack_start(GTK_BOX(body), su.notes, FALSE, FALSE, 0);
	su.bar = gtk_progress_bar_new();
	gtk_progress_bar_set_pulse_step(GTK_PROGRESS_BAR(su.bar), .08);
	gtk_widget_set_no_show_all(su.bar, TRUE);
	gtk_widget_set_margin_top(su.bar, 10);
	gtk_box_pack_start(GTK_BOX(body), su.bar, FALSE, FALSE, 0);
	su.line = note_new("");
	gtk_label_set_ellipsize(GTK_LABEL(su.line), PANGO_ELLIPSIZE_END);
	gtk_widget_set_no_show_all(su.line, TRUE);
	gtk_box_pack_start(GTK_BOX(body), su.line, FALSE, FALSE, 0);
	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_top(buttons, 10);
	su.button = gtk_button_new_with_label("Update Now");
	gtk_style_context_add_class(gtk_widget_get_style_context(su.button), "suggested-action");
	gtk_widget_set_no_show_all(su.button, TRUE);
	g_signal_connect(su.button, "clicked", G_CALLBACK(on_button), NULL);
	su.restart = gtk_button_new_with_label("Restart…");
	gtk_widget_set_no_show_all(su.restart, TRUE);
	g_signal_connect(su.restart, "clicked", G_CALLBACK(on_restart), NULL);
	su.cancel = gtk_button_new_with_label("Cancel Update…");
	gtk_widget_set_no_show_all(su.cancel, TRUE);
	g_signal_connect(su.cancel, "clicked", G_CALLBACK(on_cancel), NULL);
	gtk_box_pack_start(GTK_BOX(buttons), su.button, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(buttons), su.restart, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(buttons), su.cancel, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(body), buttons, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(right), body, TRUE, TRUE, 0);

	GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_style_context_add_class(gtk_widget_get_style_context(foot), "g4su-foot");
	su.auto_check = gtk_check_button_new_with_label("Automatically keep my Mac up to date");
	g_signal_connect(su.auto_check, "toggled", G_CALLBACK(on_auto), NULL);
	gtk_box_pack_start(GTK_BOX(foot), su.auto_check, FALSE, FALSE, 0);
	GtkWidget *advanced = gtk_menu_button_new();
	gtk_button_set_label(GTK_BUTTON(advanced), "Advanced…");
	GtkWidget *pop = gtk_popover_new(advanced), *items = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_set_border_width(GTK_CONTAINER(items), 6);
	popover_item(items, "Check for Updates Now", G_CALLBACK(on_check_item), pop);
	popover_item(items, "Show Software Update's Log", G_CALLBACK(on_log_item), pop);
	popover_item(items, "Open the Software Update Window", G_CALLBACK(on_window_item), pop);
	su.restore_item = popover_item(items, "Put Back the Previous System…", G_CALLBACK(on_restore_item), pop);
	gtk_widget_show_all(items);
	gtk_widget_set_no_show_all(su.restore_item, TRUE);
	gtk_widget_hide(su.restore_item);
	gtk_container_add(GTK_CONTAINER(pop), items);
	gtk_menu_button_set_popover(GTK_MENU_BUTTON(advanced), pop);
	gtk_box_pack_end(GTK_BOX(foot), advanced, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(right), foot, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(frame), right, TRUE, TRUE, 0);

	su.live_note = row_note(page, "G4 Linux is running from the disc: install it to get updates.");
	gtk_widget_set_no_show_all(su.live_note, TRUE);
	/* (About This PowerBook, iBook...: as the G4 menu names it.) */
	g_autofree char *mf = sys_path("/proc/device-tree/model"), *model = NULL;
	g_autofree char *tf = sys_path(DATA "/models.txt"), *table = NULL;
	if (g_file_get_contents(mf, &model, NULL, NULL) && g_file_get_contents(tf, &table, NULL, NULL)) {
		g_strstrip(model);
		g_auto(GStrv) lines = g_strsplit(table, "\n", -1);
		for (char **l = lines; *l; l++) {
			g_auto(GStrv) f = g_strsplit(*l, "|", 4);
			if (g_strv_length(f) == 4 && !strcmp(f[0], model) && g_str_has_suffix(f[2], " G4")) {
				g_autofree char *kind = g_strndup(f[2], strlen(f[2]) - 3);
				g_autofree char *label = g_strdup_printf("About This %s…", kind);
				gtk_button_set_label(GTK_BUTTON(su.about), label);
			}
		}
	}
	update_shown();
	return page;
}
