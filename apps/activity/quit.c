/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Quitting a process, as the Mac's Activity Monitor does: it asks first, with Quit
 * (SIGTERM: the process may tidy up), Force Quit (SIGKILL: at once) and Cancel. A
 * process that hasn't quit four seconds after being asked is offered Force Quit.
 *
 * This person's own processes are signalled here, once their start time shows they are
 * still the ones that were chosen (pidsig.h). Anyone else's go through pkexec and
 * g4-activity-signal, which checks the same and more as root, after polkit has asked
 * for an administrator's password (org.g4linux.activity.signal). */
#include "activity.h"
#include "pidsig.h"

#include <sys/wait.h>

enum { ANS_CANCEL, ANS_OK, ANS_OTHER };

typedef void (*Answer)(int response, gpointer data);

typedef struct {
	int pid;
	unsigned long long start;
	char *name;
	GtkWindow *parent;          /* weak: may go */
	int sig;
	gboolean follow;            /* a Quit: offer Force Quit if it doesn't */
	int tries;
	GtkWidget *combo;
} Job;

static Job *job_new(GtkWindow *parent, int pid, unsigned long long start)
{
	Job *j = g_new0(Job, 1);
	j->pid = pid;
	j->start = start;
	Proc *p = procs_find(pid, start);
	j->name = g_strdup(p ? p->name : "the process");
	j->parent = parent;
	if (parent)
		g_object_add_weak_pointer(G_OBJECT(parent), (gpointer *)&j->parent);
	return j;
}

static void job_free(Job *j)
{
	if (j->parent)
		g_object_remove_weak_pointer(G_OBJECT(j->parent), (gpointer *)&j->parent);
	g_free(j->name);
	g_free(j);
}

/* ---- A Mac-like alert: the app's icon, a bold question, a line more, buttons ---- */

typedef struct {
	Answer cb;
	gpointer data;
	GtkWidget *win;
	gboolean answered;
} Ask;

static void ask_answer(Ask *a, int r)
{
	if (a->answered)
		return;
	a->answered = TRUE;
	gtk_widget_hide(a->win);
	a->cb(r, a->data);
	gtk_widget_destroy(a->win);
}

static void on_ask_btn(GtkButton *b, Ask *a)
{
	ask_answer(a, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "r")));
}

static gboolean on_ask_key(GtkWidget *w, GdkEventKey *e, Ask *a)
{
	(void)w;
	if (e->keyval == GDK_KEY_Escape) {
		ask_answer(a, ANS_CANCEL);
		return TRUE;
	}
	/* Return is the default button's, as on the Mac, unless a button has the focus
	 * (the signal menu, whose own button has it, would otherwise only open again). */
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(a->win));
	gboolean on_button = GTK_IS_BUTTON(focus) && !gtk_widget_get_ancestor(focus, GTK_TYPE_COMBO_BOX);
	if ((e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter) && !on_button) {
		ask_answer(a, ANS_OK);
		return TRUE;
	}
	return FALSE;
}

static gboolean on_ask_delete(GtkWidget *w, GdkEvent *e, Ask *a)
{
	(void)w;
	(void)e;
	ask_answer(a, ANS_CANCEL);
	return TRUE;
}

static GtkWidget *ask_button(Ask *a, const char *label, int r)
{
	GtkWidget *b = gtk_button_new_with_label(label);
	g_object_set_data(G_OBJECT(b), "r", GINT_TO_POINTER(r));
	g_signal_connect(b, "clicked", G_CALLBACK(on_ask_btn), a);
	return b;
}

/* OTHER, if given, sits at the left, apart, as Force Quit does on the Mac. EXTRA, if
 * given, goes under the text (the Send Signal menu). */
static GtkWidget *ask(GtkWindow *parent, const char *title, const char *text, GtkWidget *extra,
		      const char *other, const char *cancel, const char *ok, Answer cb, gpointer data)
{
	Ask *a = g_new0(Ask, 1);
	a->cb = cb;
	a->data = data;
	GtkWidget *w = a->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	g_object_set_data_full(G_OBJECT(w), "ask", a, g_free);
	act_add_class(w, "g4-activity-dialog");
	gtk_window_set_title(GTK_WINDOW(w), "");
	gtk_window_set_transient_for(GTK_WINDOW(w), parent);
	gtk_window_set_modal(GTK_WINDOW(w), TRUE);
	gtk_window_set_destroy_with_parent(GTK_WINDOW(w), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(w), FALSE);
	gtk_window_set_type_hint(GTK_WINDOW(w), GDK_WINDOW_TYPE_HINT_DIALOG);
	gtk_window_set_position(GTK_WINDOW(w), GTK_WIN_POS_CENTER_ON_PARENT);
	g_signal_connect(w, "key-press-event", G_CALLBACK(on_ask_key), a);
	g_signal_connect(w, "delete-event", G_CALLBACK(on_ask_delete), a);

	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	gtk_container_set_border_width(GTK_CONTAINER(h), 18);
	gtk_container_add(GTK_CONTAINER(w), h);
	GdkPixbuf *icon = act_icon("g4-activity", 64);
	GtkWidget *img = icon ? gtk_image_new_from_pixbuf(icon) : gtk_image_new();
	gtk_widget_set_size_request(img, 64, 64);
	gtk_widget_set_valign(img, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(h), img, FALSE, FALSE, 0);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_box_pack_start(GTK_BOX(h), v, TRUE, TRUE, 0);
	GtkWidget *t = gtk_label_new(title);
	act_add_class(t, "title");
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_label_set_line_wrap(GTK_LABEL(t), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(t), 44);
	gtk_box_pack_start(GTK_BOX(v), t, FALSE, FALSE, 0);
	GtkWidget *x = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(x), 0);
	gtk_label_set_line_wrap(GTK_LABEL(x), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(x), 50);
	gtk_box_pack_start(GTK_BOX(v), x, FALSE, FALSE, 0);
	if (extra)
		gtk_box_pack_start(GTK_BOX(v), extra, FALSE, FALSE, 4);

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_top(row, 10);
	if (other)
		gtk_box_pack_start(GTK_BOX(row), ask_button(a, other, ANS_OTHER), FALSE, FALSE, 0);
	GtkWidget *okb = ask_button(a, ok, ANS_OK);
	act_add_class(okb, "suggested-action");
	gtk_widget_set_can_default(okb, TRUE);
	gtk_box_pack_end(GTK_BOX(row), okb, FALSE, FALSE, 0);
	if (cancel)
		gtk_box_pack_end(GTK_BOX(row), ask_button(a, cancel, ANS_CANCEL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), row, FALSE, FALSE, 0);
	gtk_widget_show_all(w);
	gtk_widget_grab_default(okb);
	gtk_widget_grab_focus(okb);
	return w;
}

static void told(int r, gpointer data)
{
	(void)r;
	(void)data;
}

/* Something went wrong: the same alert, with OK alone. */
static void tell(GtkWindow *parent, const char *title, const char *text)
{
	ask(parent, title, text ? text : "", NULL, NULL, NULL, "OK", told, NULL);
}

/* ---- Sending ---- */

/* After SIGTERM: has it gone? Looked at twice a second for four seconds. */
static gboolean watch(gpointer data)
{
	Job *j = data;
	if (!proc_alive(j->pid, j->start)) {
		job_free(j);
		return G_SOURCE_REMOVE;
	}
	if (++j->tries < 8)
		return G_SOURCE_CONTINUE;
	quit_force(j->parent, j->pid, j->start);
	job_free(j);
	return G_SOURCE_REMOVE;
}

static void sent(Job *j)
{
	if (j->follow) {
		j->tries = 0;
		g_timeout_add(500, watch, j);
	} else {
		job_free(j);
	}
}

static void on_helper_done(GPid child, gint status, gpointer data)
{
	Job *j = data;
	g_spawn_close_pid(child);
	int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	g_autofree char *head = g_strdup_printf("“%s” couldn't be quit.", j->name);
	switch (code) {
	case 0:
		sent(j);
		return;
	case 126:                                       /* the password dialog was cancelled */
		break;
	case 127:
		tell(j->parent, head, "Only an administrator can quit another user's process, and the password wasn't accepted.");
		break;
	case 3:
		tell(j->parent, head, "It is part of the system, which Activity Monitor won't stop.");
		break;
	case 4:
		break;                                  /* it had quit already */
	default:
		tell(j->parent, head, "Sending it the signal failed.");
		break;
	}
	job_free(j);
}

/* Another user's process: pkexec and the helper. */
static void deliver_as_admin(Job *j)
{
	const char *helper = g_getenv("G4_ACTIVITY_HELPER");
	const char *pk = g_getenv("G4_ACTIVITY_PKEXEC");
	g_autofree char *pkexec = pk ? g_strdup(pk) : g_find_program_in_path("pkexec");
	if (!helper)
		helper = ACT_HELPER;
	if (!pkexec) {
		g_autofree char *head = g_strdup_printf("“%s” belongs to another user.", j->name);
		tell(j->parent, head, "Quitting it needs pkexec (polkit), which isn't installed.");
		job_free(j);
		return;
	}
	char pid[16], start[24];
	snprintf(pid, sizeof pid, "%d", j->pid);
	snprintf(start, sizeof start, "%llu", j->start);
	char *argv[] = {pkexec, (char *)helper, (char *)pidsig_name(j->sig), pid, start, NULL};
	GPid child;
	GError *e = NULL;
	if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &child, &e)) {
		g_autofree char *head = g_strdup_printf("“%s” couldn't be quit.", j->name);
		tell(j->parent, head, e->message);
		g_error_free(e);
		job_free(j);
		return;
	}
	g_child_watch_add(child, on_helper_done, j);
}

static void deliver(Job *j)
{
	Proc *p = procs_find(j->pid, j->start);
	if (p && (p->uid == getuid() || geteuid() == 0)) {
		int e = pid_signal_checked(j->pid, j->start, j->sig);
		if (!e) {
			sent(j);
			return;
		}
		if (e == ESRCH) {                       /* gone already */
			job_free(j);
			return;
		}
		if (e != EPERM) {
			g_autofree char *head = g_strdup_printf("“%s” couldn't be quit.", j->name);
			tell(j->parent, head, g_strerror(e));
			job_free(j);
			return;
		}
	}
	deliver_as_admin(j);
}

/* ---- The questions ---- */

static void on_quit_answer(int r, gpointer data)
{
	Job *j = data;
	if (r == ANS_CANCEL) {
		job_free(j);
		return;
	}
	j->sig = r == ANS_OK ? SIGTERM : SIGKILL;
	j->follow = r == ANS_OK;
	deliver(j);
}

void quit_ask(GtkWindow *parent, int pid, unsigned long long start)
{
	Job *j = job_new(parent, pid, start);
	g_autofree char *text = g_strdup_printf("Do you really want to quit “%s”?", j->name);
	ask(parent, "Are you sure you want to quit this process?", text, NULL, "Force Quit", "Cancel", "Quit", on_quit_answer, j);
}

static void on_force_answer(int r, gpointer data)
{
	Job *j = data;
	if (r != ANS_OK) {
		job_free(j);
		return;
	}
	j->sig = SIGKILL;
	deliver(j);
}

/* It was asked to quit, and hasn't. */
void quit_force(GtkWindow *parent, int pid, unsigned long long start)
{
	Job *j = job_new(parent, pid, start);
	g_autofree char *title = g_strdup_printf("“%s” hasn't quit.", j->name);
	ask(parent, title, "It may be busy, or waiting for something. Force it to quit? Anything it hasn't saved will be lost.",
	    NULL, NULL, "Cancel", "Force Quit", on_force_answer, j);
}

static const struct { int sig; const char *label; } SIGNALS[] = {
	{SIGHUP, "Hangup (SIGHUP)"}, {SIGINT, "Interrupt (SIGINT)"}, {SIGQUIT, "Quit (SIGQUIT)"},
	{SIGTERM, "Terminate (SIGTERM)"}, {SIGKILL, "Kill (SIGKILL)"}, {SIGSTOP, "Pause (SIGSTOP)"},
	{SIGCONT, "Continue (SIGCONT)"}, {SIGUSR1, "User Defined 1 (SIGUSR1)"}, {SIGUSR2, "User Defined 2 (SIGUSR2)"},
};

static void on_signal_answer(int r, gpointer data)
{
	Job *j = data;
	int i = j->combo ? gtk_combo_box_get_active(GTK_COMBO_BOX(j->combo)) : -1;
	if (r != ANS_OK || i < 0) {
		job_free(j);
		return;
	}
	j->sig = SIGNALS[i].sig;
	j->combo = NULL;
	deliver(j);
}

void signal_ask(GtkWindow *parent, int pid, unsigned long long start)
{
	Job *j = job_new(parent, pid, start);
	j->combo = gtk_combo_box_text_new();
	for (guint i = 0; i < G_N_ELEMENTS(SIGNALS); i++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(j->combo), SIGNALS[i].label);
	gtk_combo_box_set_active(GTK_COMBO_BOX(j->combo), 3);
	g_autofree char *text = g_strdup_printf("Choose the signal to send to “%s” (PID %d):", j->name, pid);
	ask(parent, "Send a signal to this process?", text, j->combo, NULL, "Cancel", "Send", on_signal_answer, j);
}
