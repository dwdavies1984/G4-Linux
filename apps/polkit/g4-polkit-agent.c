/* g4-polkit-agent: G4 Linux's password prompt for administrators' tasks, in place of
 * polkit-gnome's. When a program asks polkit for something only an administrator
 * may do (Software Update, the App Store, `pkexec`), polkit asks the session's agent,
 * and this asks the person, as the Mac does:
 *
 *   [padlock]  Software Update wants to make changes.
 *              Enter your password to allow this.
 *
 *              User Name:  Dylan Davies         (a choice, if polkit offers several)
 *               Password:  ••••••••
 *                                               [Cancel]  [OK]
 *
 * The password goes to polkit's own helper (polkit-agent-helper-1, which runs PAM as
 * root) through polkit-agent-1, and is wiped here once it's sent. Requests come one at
 * a time; others wait their turn.
 *
 * g4-session starts it once per session (and again if it stops). */
#define _GNU_SOURCE
#define POLKIT_AGENT_I_KNOW_API_IS_SUBJECT_TO_CHANGE
#include <polkitagent/polkitagent.h>
#include <gtk/gtk.h>
#include <grp.h>
#include <math.h>
#include <pwd.h>
#include <string.h>
#include <unistd.h>

#define VERSION "1"

/* ---- Who's asking ---- */

/* The programs G4 Linux runs through pkexec, by the name people know them by. */
static const struct { const char *exe, *name; } PROGRAMS[] = {
	{"g4-update", "Software Update"}, {"g4-power", "Energy Saver"}, {"g4-help-stop", "Help"},
	{"g4-install", "Install G4 Linux"}, {"g4-wifi-firmware", "Wi-Fi"}, {"g4-activity-signal", "Activity Monitor"},
};
/* And the programs that ask, where their windows don't say. */
static const struct { const char *exe, *name; } CALLERS[] = {
	{"g4-store", "App Store"}, {"g4-shell", "G4 Linux"}, {"g4-files", "Files"}, {"g4-terminal", "Terminal"},
	{"g4-music", "Music"}, {"g4-text", "Text"}, {"g4-pictures", "Pictures"}, {"g4-sysinfo", "System Information"},
	{"g4-welcome", "G4 Linux"}, {"xterm", "Terminal"}, {"gvfsd", "Files"}, {"udisksctl", "Files"},
	{"g4-activity", "Activity Monitor"}, {"g4-diskutil", "Disk Utility"},
};
/* Go past these to whatever started them. */
static const char *PASS_THROUGH[] = {"sh", "bash", "dash", "zsh", "env", "pkexec", "sudo", "python3", "perl", "busybox", "timeout", NULL};

static char *exe_of(pid_t pid)
{
	g_autofree char *link = g_strdup_printf("/proc/%d/exe", (int)pid);
	g_autofree char *exe = g_file_read_link(link, NULL);
	if (!exe)
		return NULL;
	char *del = strstr(exe, " (deleted)");
	if (del)
		*del = 0;
	return g_path_get_basename(exe);
}

static pid_t parent_of(pid_t pid)
{
	g_autofree char *path = g_strdup_printf("/proc/%d/stat", (int)pid), *stat = NULL;
	if (!g_file_get_contents(path, &stat, NULL, NULL))
		return 0;
	char *p = strrchr(stat, ')');
	int ppid = 0;
	return p && sscanf(p + 2, "%*c %d", &ppid) == 1 ? ppid : 0;
}

/* A program's name from its menu entry: the .desktop file whose command it is. */
static char *desktop_name(const char *exe)
{
	const char *const *dirs = g_get_system_data_dirs();
	g_autoptr(GPtrArray) places = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(places, g_build_filename(g_get_user_data_dir(), "applications", NULL));
	for (int i = 0; dirs[i]; i++)
		g_ptr_array_add(places, g_build_filename(dirs[i], "applications", NULL));
	g_ptr_array_add(places, g_strdup("/Applications"));
	for (guint i = 0; i < places->len; i++) {
		g_autoptr(GDir) d = g_dir_open(places->pdata[i], 0, NULL);
		for (const char *n; d && (n = g_dir_read_name(d));) {
			if (!g_str_has_suffix(n, ".desktop"))
				continue;
			g_autofree char *f = g_build_filename(places->pdata[i], n, NULL);
			g_autoptr(GKeyFile) k = g_key_file_new();
			if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
				continue;
			g_autofree char *cmd = g_key_file_get_string(k, "Desktop Entry", "Exec", NULL);
			g_auto(GStrv) words = cmd ? g_strsplit(cmd, " ", 2) : NULL;
			g_autofree char *base = words && words[0] ? g_path_get_basename(words[0]) : NULL;
			if (base && !strcmp(base, exe))
				return g_key_file_get_locale_string(k, "Desktop Entry", "Name", NULL, NULL);
		}
	}
	return NULL;
}

static const char *known(const char *exe, gboolean program)
{
	if (program) {
		for (guint i = 0; i < G_N_ELEMENTS(PROGRAMS); i++)
			if (!strcmp(exe, PROGRAMS[i].exe))
				return PROGRAMS[i].name;
		return NULL;
	}
	for (guint i = 0; i < G_N_ELEMENTS(CALLERS); i++)
		if (!strcmp(exe, CALLERS[i].exe))
			return CALLERS[i].name;
	return NULL;
}

/* What pkexec is to run: from pkexec's own command line (polkit passes its process
 * as the caller), else from polkit's message ("...to run `/usr/bin/g4-update --yes'
 * as the super user"). */
static char *pkexec_program(PolkitDetails *details, const char *message)
{
	const char *caller = details ? polkit_details_lookup(details, "polkit.caller-pid") : NULL;
	if (caller) {
		g_autofree char *path = g_strdup_printf("/proc/%d/cmdline", atoi(caller)), *cmd = NULL;
		gsize len = 0;
		if (g_file_get_contents(path, &cmd, &len, NULL) && len) {
			const char *end = cmd + len, *a = cmd;
			g_autofree char *zero = g_path_get_basename(a);
			if (!strcmp(zero, "pkexec"))
				for (a += strlen(a) + 1; a < end; a += strlen(a) + 1) {
					if (!strcmp(a, "--user") || !strcmp(a, "-u")) {
						a += strlen(a) + 1;     /* (and its value) */
						continue;
					}
					if (a[0] != '-')
						return g_path_get_basename(a);
				}
		}
	}
	const char *q = message ? strchr(message, '`') : NULL;
	if (q && q[1]) {
		g_autofree char *path = g_strndup(q + 1, strcspn(q + 1, " '"));
		return *path ? g_path_get_basename(path) : NULL;
	}
	return NULL;
}

/* The name the heading uses: a program G4 Linux knows; else the program that asked
 * (past any shell it ran through); else what pkexec is to run; else "A program". */
static char *who_asks(const char *action, PolkitDetails *details, const char *message)
{
	g_autofree char *run = !g_strcmp0(action, "org.freedesktop.policykit.exec") ? pkexec_program(details, message) : NULL;
	if (run && known(run, TRUE))
		return g_strdup(known(run, TRUE));
	const char *pid_s = details ? polkit_details_lookup(details, "polkit.subject-pid") : NULL;
	pid_t pid = pid_s ? (pid_t)atoi(pid_s) : 0;
	for (int depth = 0; pid > 1 && depth < 6; depth++, pid = parent_of(pid)) {
		g_autofree char *exe = exe_of(pid);
		if (!exe)
			break;
		if (g_strv_contains(PASS_THROUGH, exe) || g_str_has_prefix(exe, "python"))
			continue;
		if (known(exe, FALSE))
			return g_strdup(known(exe, FALSE));
		char *name = desktop_name(exe);
		if (name)
			return name;
		break;
	}
	if (run)
		return g_strdup_printf("“%s”", run);   /* a program with no name of its own: its command */
	return g_strdup("A program");
}

/* ---- The people who may answer ---- */

typedef struct {
	PolkitIdentity *id;
	char *login, *name;
	uid_t uid;
} Person;

static void person_free(Person *p)
{
	g_object_unref(p->id);
	g_free(p->login);
	g_free(p->name);
	g_free(p);
}

static void add_person(GPtrArray *people, uid_t uid)
{
	for (guint i = 0; i < people->len; i++)
		if (((Person *)people->pdata[i])->uid == uid)
			return;
	struct passwd *pw = getpwuid(uid);
	if (!pw)
		return;
	Person *p = g_new0(Person, 1);
	p->id = polkit_unix_user_new(uid);
	p->uid = uid;
	p->login = g_strdup(pw->pw_name);
	g_auto(GStrv) gecos = g_strsplit(pw->pw_gecos ? pw->pw_gecos : "", ",", 2);
	p->name = g_strdup(gecos[0] && *gecos[0] ? gecos[0] : pw->pw_name);
	g_ptr_array_add(people, p);
}

/* Users as given; groups (polkit usually expands them itself) by their members. */
static GPtrArray *people_from(GList *identities)
{
	GPtrArray *people = g_ptr_array_new_with_free_func((GDestroyNotify)person_free);
	for (GList *l = identities; l; l = l->next) {
		if (POLKIT_IS_UNIX_USER(l->data)) {
			add_person(people, polkit_unix_user_get_uid(POLKIT_UNIX_USER(l->data)));
		} else if (POLKIT_IS_UNIX_GROUP(l->data)) {
			struct group *g = getgrgid(polkit_unix_group_get_gid(POLKIT_UNIX_GROUP(l->data)));
			for (char **m = g ? g->gr_mem : NULL; m && *m; m++) {
				struct passwd *pw = getpwnam(*m);
				if (pw)
					add_person(people, pw->pw_uid);
			}
		}
	}
	/* The person at the Mac first, if they may answer; root last. */
	for (guint i = 0; i < people->len; i++)
		if (((Person *)people->pdata[i])->uid == getuid() && i) {
			gpointer me = people->pdata[i];
			memmove(people->pdata + 1, people->pdata, i * sizeof(gpointer));
			people->pdata[0] = me;
		}
	return people;
}

/* ---- A request ---- */

typedef struct {
	GTask *task;
	char *cookie, *message, *icon, *program;
	GPtrArray *people;
	GCancellable *cancellable;
	gulong cancel_id;
	GtkWidget *win, *choose, *pass, *note, *ok, *spin;
	PolkitAgentSession *session;
	char *typed;            /* the password, until the helper asks for it */
	gboolean finished;
	int tries;
} Request;

static GQueue waiting = G_QUEUE_INIT;
static Request *current;

static void request_next(void);

static void wipe(char **s)
{
	if (*s) {
		explicit_bzero(*s, strlen(*s));
		g_free(*s);
		*s = NULL;
	}
}

static void session_drop(Request *r)
{
	if (!r->session)
		return;
	g_signal_handlers_disconnect_by_data(r->session, r);
	polkit_agent_session_cancel(r->session);
	g_object_unref(r->session);
	r->session = NULL;
}

/* Done, one way or the other: answer polkit, close the window, and on to the next. */
static void finish(Request *r, gboolean ok, const char *why)
{
	if (r->finished)
		return;
	r->finished = TRUE;
	wipe(&r->typed);
	session_drop(r);
	if (r->cancel_id)
		g_cancellable_disconnect(r->cancellable, r->cancel_id);
	r->cancel_id = 0;
	if (r->pass)
		gtk_entry_set_text(GTK_ENTRY(r->pass), "");
	if (r->win)
		gtk_widget_destroy(r->win);
	r->win = NULL;
	if (ok)
		g_task_return_boolean(r->task, TRUE);
	else
		g_task_return_new_error(r->task, POLKIT_ERROR, POLKIT_ERROR_CANCELLED, "%s", why ? why : "Cancelled");
	g_object_unref(r->task);
	g_ptr_array_unref(r->people);
	g_free(r->cookie);
	g_free(r->message);
	g_free(r->icon);
	g_free(r->program);
	if (r->cancellable)
		g_object_unref(r->cancellable);
	gboolean was_current = r == current;
	if (!was_current)
		g_queue_remove(&waiting, r);
	g_free(r);
	if (was_current) {
		current = NULL;
		request_next();
	}
}

static gboolean cancelled_idle(gpointer u)
{
	Request *r = u;
	finish(r, FALSE, "The program that asked has stopped asking");
	return G_SOURCE_REMOVE;
}

static void on_cancelled(GCancellable *c, gpointer u)
{
	(void)c;
	g_idle_add(cancelled_idle, u);
}

/* ---- Talking to polkit's helper ---- */

static void say_note(Request *r, const char *text, gboolean error)
{
	gtk_label_set_text(GTK_LABEL(r->note), text ? text : "");
	GtkStyleContext *sc = gtk_widget_get_style_context(r->note);
	if (error)
		gtk_style_context_add_class(sc, "g4-auth-error");
	else
		gtk_style_context_remove_class(sc, "g4-auth-error");
}

static void busy(Request *r, gboolean on)
{
	gtk_widget_set_sensitive(r->pass, !on);
	gtk_widget_set_sensitive(r->ok, !on);
	if (r->choose)
		gtk_widget_set_sensitive(r->choose, !on);
	if (on)
		gtk_spinner_start(GTK_SPINNER(r->spin));
	else
		gtk_spinner_stop(GTK_SPINNER(r->spin));
	gtk_widget_set_visible(r->spin, on);
}

static void on_request(PolkitAgentSession *s, const char *prompt, gboolean echo, gpointer u)
{
	Request *r = u;
	if (r->typed) {
		polkit_agent_session_response(s, r->typed);
		wipe(&r->typed);
		return;
	}
	/* A second question (a code, a new password): asked in the same field. */
	busy(r, FALSE);
	say_note(r, prompt, FALSE);
	gtk_entry_set_visibility(GTK_ENTRY(r->pass), echo);
	gtk_entry_set_text(GTK_ENTRY(r->pass), "");
	gtk_widget_grab_focus(r->pass);
}

static void on_show_error(PolkitAgentSession *s, const char *text, gpointer u)
{
	(void)s;
	say_note(u, text, TRUE);
}

static void on_show_info(PolkitAgentSession *s, const char *text, gpointer u)
{
	(void)s;
	say_note(u, text, FALSE);
}

static gboolean shake_step(gpointer u)
{
	GtkWidget *w = u;
	if (gtk_widget_in_destruction(w) || !gtk_widget_get_visible(w))
		return G_SOURCE_REMOVE;
	int *n = g_object_get_data(G_OBJECT(w), "g4-shake"), x0 = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "g4-x"));
	static const int at[] = {-10, 10, -8, 8, -5, 5, -2, 0};
	int x, y;
	gtk_window_get_position(GTK_WINDOW(w), &x, &y);
	gtk_window_move(GTK_WINDOW(w), x0 + at[*n], y);
	if (++*n < (int)G_N_ELEMENTS(at))
		return G_SOURCE_CONTINUE;
	g_object_set_data(G_OBJECT(w), "g4-shake", NULL);
	return G_SOURCE_REMOVE;
}

/* Wrong: the window shakes its head, as the Mac's does. */
static void shake(GtkWidget *w)
{
	if (g_object_get_data(G_OBJECT(w), "g4-shake"))
		return;
	int x, y;
	gtk_window_get_position(GTK_WINDOW(w), &x, &y);
	g_object_set_data_full(G_OBJECT(w), "g4-shake", g_new0(int, 1), g_free);
	g_object_set_data(G_OBJECT(w), "g4-x", GINT_TO_POINTER(x));
	g_timeout_add_full(G_PRIORITY_DEFAULT, 40, shake_step, g_object_ref(w), g_object_unref);
}

static void on_completed(PolkitAgentSession *s, gboolean gained, gpointer u)
{
	(void)s;
	Request *r = u;
	session_drop(r);
	if (gained) {
		finish(r, TRUE, NULL);
		return;
	}
	r->tries++;
	busy(r, FALSE);
	gtk_entry_set_visibility(GTK_ENTRY(r->pass), FALSE);
	gtk_entry_set_text(GTK_ENTRY(r->pass), "");
	gtk_widget_grab_focus(r->pass);
	if (!*gtk_label_get_text(GTK_LABEL(r->note)) || !gtk_style_context_has_class(gtk_widget_get_style_context(r->note), "g4-auth-error"))
		say_note(r, "That password didn’t work. Try again.", TRUE);
	shake(r->win);
}

static Person *chosen(Request *r)
{
	int i = r->choose ? gtk_combo_box_get_active(GTK_COMBO_BOX(r->choose)) : 0;
	return r->people->pdata[i >= 0 && (guint)i < r->people->len ? i : 0];
}

static void on_ok(GtkWidget *w, gpointer u)
{
	(void)w;
	Request *r = u;
	if (!gtk_widget_get_sensitive(r->ok))
		return;
	wipe(&r->typed);
	r->typed = g_strdup(gtk_entry_get_text(GTK_ENTRY(r->pass)));
	say_note(r, "", FALSE);
	busy(r, TRUE);
	if (r->session) {
		/* Answering a second question. */
		polkit_agent_session_response(r->session, r->typed);
		wipe(&r->typed);
		return;
	}
	r->session = polkit_agent_session_new(chosen(r)->id, r->cookie);
	g_signal_connect(r->session, "request", G_CALLBACK(on_request), r);
	g_signal_connect(r->session, "show-error", G_CALLBACK(on_show_error), r);
	g_signal_connect(r->session, "show-info", G_CALLBACK(on_show_info), r);
	g_signal_connect(r->session, "completed", G_CALLBACK(on_completed), r);
	polkit_agent_session_initiate(r->session);
}

static void on_cancel(GtkWidget *w, gpointer u)
{
	(void)w;
	finish(u, FALSE, "Authentication dialog was dismissed by the user");
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e;
	finish(u, FALSE, "Authentication dialog was dismissed by the user");
	return TRUE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w;
	if (e->keyval == GDK_KEY_Escape) {
		finish(u, FALSE, "Authentication dialog was dismissed by the user");
		return TRUE;
	}
	return FALSE;
}

/* ---- The window ---- */

/* The Mac's padlock, drawn: the shackle, and the body with a keyhole; the asking
 * program's icon (or the action's) in the corner. */
static gboolean draw_lock(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w;
	Request *r = u;
	double cx = 34, top = 6;
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_arc(cr, cx, top + 19, 13, G_PI, 2 * G_PI);
	cairo_line_to(cr, cx + 13, top + 30);
	cairo_move_to(cr, cx - 13, top + 19);
	cairo_line_to(cr, cx - 13, top + 30);
	cairo_set_line_width(cr, 6.5);
	cairo_pattern_t *steel = cairo_pattern_create_linear(cx - 16, 0, cx + 16, 0);
	cairo_pattern_add_color_stop_rgb(steel, 0, .62, .63, .66);
	cairo_pattern_add_color_stop_rgb(steel, .45, .92, .93, .95);
	cairo_pattern_add_color_stop_rgb(steel, 1, .55, .56, .59);
	cairo_set_source(cr, steel);
	cairo_stroke(cr);
	cairo_pattern_destroy(steel);
	double bx = cx - 22, by = top + 28, bw = 44, bh = 34, rr = 6;
	cairo_new_sub_path(cr);
	cairo_arc(cr, bx + bw - rr, by + rr, rr, -G_PI / 2, 0);
	cairo_arc(cr, bx + bw - rr, by + bh - rr, rr, 0, G_PI / 2);
	cairo_arc(cr, bx + rr, by + bh - rr, rr, G_PI / 2, G_PI);
	cairo_arc(cr, bx + rr, by + rr, rr, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
	cairo_pattern_t *gold = cairo_pattern_create_linear(0, by, 0, by + bh);
	cairo_pattern_add_color_stop_rgb(gold, 0, .99, .83, .38);
	cairo_pattern_add_color_stop_rgb(gold, 1, .86, .56, .13);
	cairo_set_source(cr, gold);
	cairo_fill_preserve(cr);
	cairo_pattern_destroy(gold);
	cairo_set_source_rgba(cr, .45, .28, .02, .55);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	cairo_arc(cr, cx, by + 13, 4, 0, 2 * G_PI);
	cairo_move_to(cr, cx - 2, by + 15);
	cairo_line_to(cr, cx - 3, by + 25);
	cairo_line_to(cr, cx + 3, by + 25);
	cairo_line_to(cr, cx + 2, by + 15);
	cairo_set_source_rgba(cr, .35, .2, .02, .75);
	cairo_fill(cr);
	if (r->icon && *r->icon) {
		g_autoptr(GdkPixbuf) p = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), r->icon, 30,
								  GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
		if (p) {
			gdk_cairo_set_source_pixbuf(cr, p, 40, 42);
			cairo_paint(cr);
		}
	}
	return FALSE;
}

static GtkWidget *label(const char *text, const char *class, int width_chars)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	if (width_chars)
		gtk_label_set_max_width_chars(GTK_LABEL(l), width_chars);
	if (class)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), class);
	return l;
}

static void show_request(Request *r)
{
	GtkWidget *w = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	r->win = w;
	gtk_window_set_title(GTK_WINDOW(w), r->program);
	gtk_window_set_resizable(GTK_WINDOW(w), FALSE);
	gtk_window_set_position(GTK_WINDOW(w), GTK_WIN_POS_CENTER);
	gtk_window_set_keep_above(GTK_WINDOW(w), TRUE);
	gtk_window_set_type_hint(GTK_WINDOW(w), GDK_WINDOW_TYPE_HINT_DIALOG);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(w), TRUE);
	gtk_window_set_urgency_hint(GTK_WINDOW(w), TRUE);
	gtk_window_set_icon_name(GTK_WINDOW(w), "dialog-password");
	gtk_style_context_add_class(gtk_widget_get_style_context(w), "g4-auth");
	g_signal_connect(w, "delete-event", G_CALLBACK(on_delete), r);
	g_signal_connect(w, "key-press-event", G_CALLBACK(on_key), r);

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	gtk_container_set_border_width(GTK_CONTAINER(row), 18);
	gtk_container_add(GTK_CONTAINER(w), row);
	GtkWidget *lock = gtk_drawing_area_new();
	gtk_widget_set_size_request(lock, 72, 76);
	gtk_widget_set_valign(lock, GTK_ALIGN_START);
	g_signal_connect(lock, "draw", G_CALLBACK(draw_lock), r);
	gtk_box_pack_start(GTK_BOX(row), lock, FALSE, FALSE, 0);

	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);
	g_autofree char *heading = g_strdup_printf("%s wants to make changes.", r->program);
	gtk_box_pack_start(GTK_BOX(col), label(heading, "g4-auth-title", 36), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), label("Enter your password to allow this.", "g4-auth-text", 40), FALSE, FALSE, 0);
	if (r->message && *r->message)
		gtk_box_pack_start(GTK_BOX(col), label(r->message, "g4-auth-detail", 46), FALSE, FALSE, 0);

	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
	gtk_widget_set_margin_top(grid, 12);
	GtkWidget *l1 = label("User Name:", "g4-auth-key", 0), *l2 = label("Password:", "g4-auth-key", 0);
	gtk_label_set_xalign(GTK_LABEL(l1), 1);
	gtk_label_set_xalign(GTK_LABEL(l2), 1);
	gtk_grid_attach(GTK_GRID(grid), l1, 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), l2, 0, 1, 1, 1);
	if (r->people->len > 1) {
		/* Several may answer: the person at the Mac first. */
		r->choose = gtk_combo_box_text_new();
		for (guint i = 0; i < r->people->len; i++) {
			Person *p = r->people->pdata[i];
			g_autofree char *item = strcmp(p->name, p->login) ? g_strdup_printf("%s (%s)", p->name, p->login) : g_strdup(p->name);
			gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(r->choose), item);
		}
		gtk_combo_box_set_active(GTK_COMBO_BOX(r->choose), 0);
		gtk_grid_attach(GTK_GRID(grid), r->choose, 1, 0, 1, 1);
	} else {
		GtkWidget *name = label(((Person *)r->people->pdata[0])->name, "g4-auth-name", 0);
		gtk_grid_attach(GTK_GRID(grid), name, 1, 0, 1, 1);
	}
	r->pass = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(r->pass), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(r->pass), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_activates_default(GTK_ENTRY(r->pass), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(r->pass), 24);
	gtk_widget_set_hexpand(r->pass, TRUE);
	gtk_grid_attach(GTK_GRID(grid), r->pass, 1, 1, 1, 1);
	gtk_box_pack_start(GTK_BOX(col), grid, FALSE, FALSE, 0);

	r->note = label("", "g4-auth-note", 46);
	gtk_widget_set_margin_top(r->note, 4);
	gtk_box_pack_start(GTK_BOX(col), r->note, FALSE, FALSE, 0);

	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_top(buttons, 10);
	r->spin = gtk_spinner_new();
	gtk_box_pack_start(GTK_BOX(buttons), r->spin, FALSE, FALSE, 0);
	r->ok = gtk_button_new_with_label("OK");
	GtkWidget *cancel = gtk_button_new_with_label("Cancel");
	gtk_style_context_add_class(gtk_widget_get_style_context(r->ok), "suggested-action");
	gtk_widget_set_size_request(r->ok, 78, -1);
	gtk_widget_set_size_request(cancel, 78, -1);
	gtk_box_pack_end(GTK_BOX(buttons), r->ok, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(buttons), cancel, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), buttons, FALSE, FALSE, 0);
	g_signal_connect(r->ok, "clicked", G_CALLBACK(on_ok), r);
	g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel), r);
	gtk_widget_set_can_default(r->ok, TRUE);
	gtk_window_set_default(GTK_WINDOW(w), r->ok);

	gtk_widget_show_all(w);
	gtk_widget_hide(r->spin);
	gtk_widget_grab_focus(r->pass);
	gtk_window_present_with_time(GTK_WINDOW(w), GDK_CURRENT_TIME);
}

static void request_next(void)
{
	if (current || g_queue_is_empty(&waiting))
		return;
	current = g_queue_pop_head(&waiting);
	show_request(current);
}

/* ---- polkit's listener ---- */

typedef struct { PolkitAgentListener parent; } G4Listener;
typedef struct { PolkitAgentListenerClass parent_class; } G4ListenerClass;
G_DEFINE_TYPE(G4Listener, g4_listener, POLKIT_AGENT_TYPE_LISTENER)

static void initiate(PolkitAgentListener *l, const gchar *action_id, const gchar *message, const gchar *icon_name,
		     PolkitDetails *details, const gchar *cookie, GList *identities, GCancellable *cancellable,
		     GAsyncReadyCallback callback, gpointer data)
{
	GTask *task = g_task_new(l, cancellable, callback, data);
	if (g_getenv("G4_POLKIT_DEBUG")) {
		g_auto(GStrv) keys = details ? polkit_details_get_keys(details) : NULL;
		g_printerr("g4-polkit-agent: %s, \"%s\"\n", action_id, message);
		for (char **k = keys; k && *k; k++)
			g_printerr("  %s = %s\n", *k, polkit_details_lookup(details, *k));
	}
	GPtrArray *people = people_from(identities);
	if (!people->len) {
		g_ptr_array_unref(people);
		g_task_return_new_error(task, POLKIT_ERROR, POLKIT_ERROR_FAILED, "No one here may allow %s", action_id);
		g_object_unref(task);
		return;
	}
	Request *r = g_new0(Request, 1);
	r->task = task;
	r->people = people;
	r->cookie = g_strdup(cookie);
	r->message = g_strdup(message);
	r->icon = g_strdup(icon_name);
	r->program = who_asks(action_id, details, message);
	if (cancellable) {
		r->cancellable = g_object_ref(cancellable);
		r->cancel_id = g_cancellable_connect(cancellable, G_CALLBACK(on_cancelled), r, NULL);
	}
	g_queue_push_tail(&waiting, r);
	request_next();
}

static gboolean initiate_finish(PolkitAgentListener *l, GAsyncResult *res, GError **error)
{
	(void)l;
	return g_task_propagate_boolean(G_TASK(res), error);
}

static void g4_listener_init(G4Listener *l) { (void)l; }

static void g4_listener_class_init(G4ListenerClass *c)
{
	PolkitAgentListenerClass *lc = POLKIT_AGENT_LISTENER_CLASS(c);
	lc->initiate_authentication = initiate;
	lc->initiate_authentication_finish = initiate_finish;
}

static const char *CSS =
	".g4-auth .g4-auth-title { font-family: Inter; font-weight: 700; font-size: 13px; color: #1d1d1f; }"
	".g4-auth .g4-auth-text { font-family: Inter; font-size: 12px; color: #1d1d1f; }"
	".g4-auth .g4-auth-detail { font-family: Inter; font-size: 11px; color: #6e6e73; margin-top: 2px; }"
	".g4-auth .g4-auth-key { font-family: Inter; font-size: 12px; color: #1d1d1f; }"
	".g4-auth .g4-auth-name { font-family: Inter; font-size: 12px; font-weight: 600; color: #1d1d1f; }"
	".g4-auth .g4-auth-note { font-family: Inter; font-size: 11px; color: #6e6e73; }"
	".g4-auth .g4-auth-note.g4-auth-error { color: #d70015; }";

int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--version")) {
			printf("g4-polkit-agent %s, for G4 Linux\n", VERSION);
			return 0;
		}
	g_set_prgname("g4-polkit-agent");
	g_set_application_name("Password");
	gtk_init(&argc, &argv);
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	g_autoptr(GError) err = NULL;
	PolkitSubject *subject = polkit_unix_session_new_for_process_sync(getpid(), NULL, &err);
	if (!subject) {
		g_printerr("g4-polkit-agent: this isn't in a login session (%s)\n", err ? err->message : "no session");
		return 1;
	}
	PolkitAgentListener *listener = g_object_new(g4_listener_get_type(), NULL);
	gpointer handle = polkit_agent_listener_register(listener, POLKIT_AGENT_REGISTER_FLAGS_NONE, subject,
							 "/org/g4linux/PolicyKit1/AuthenticationAgent", NULL, &err);
	g_object_unref(subject);
	if (!handle) {
		g_printerr("g4-polkit-agent: can't be the session's password prompt: %s\n", err->message);
		return 1;
	}
	gtk_main();
	polkit_agent_listener_unregister(handle);
	g_object_unref(listener);
	return 0;
}
