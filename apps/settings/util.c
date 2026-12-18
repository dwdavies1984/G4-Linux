/* SPDX-License-Identifier: GPL-2.0-or-later */
/* util.c: files, programs and the menu bar, for the panes (settings.h). */
#define _GNU_SOURCE
#include "settings.h"

#include <gdk/gdkx.h>
#include <X11/Xatom.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

char *config_path(const char *name)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", name, NULL);
}

char *sys_path(const char *path)
{
	const char *root = g_getenv("G4_SETTINGS_ROOT");
	return root && *root ? g_build_filename(root, path, NULL) : g_strdup(path);
}

gboolean live_cd(void)
{
	static int live = -1;
	if (live < 0) {
		g_autofree char *cmdline = NULL;
		g_autofree char *f = sys_path("/proc/cmdline");
		live = g_getenv("G4_LIVE") != NULL;
		if (!live && g_file_get_contents(f, &cmdline, NULL, NULL)) {
			g_auto(GStrv) words = g_strsplit_set(g_strstrip(cmdline), " \t\n", -1);
			for (char **w = words; *w && !live; w++)
				live = !strcmp(*w, "g4linux.live") || g_str_has_prefix(*w, "g4linux.live=");
		}
	}
	return live;
}

/* Is this account in the group (its own, or as a member)? */
gboolean in_group(const char *group)
{
	struct group *g = getgrnam(group);
	if (!g)
		return FALSE;
	if (g->gr_gid == getgid())
		return TRUE;
	gid_t list[256];
	int n = getgroups(G_N_ELEMENTS(list), list);
	for (int i = 0; i < n; i++)
		if (list[i] == g->gr_gid)
			return TRUE;
	return FALSE;
}

void spawn(const char *const *argv)
{
	g_autoptr(GError) err = NULL;
	if (!g_spawn_async(g_get_home_dir(), (char **)argv, NULL,
			   G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, &err))
		g_printerr("g4-settings: %s: %s\n", argv[0], err->message);
}

/* This account's processes called name (/proc/PID/comm, which holds 15 letters). */
GPtrArray *my_processes(const char *name)
{
	GPtrArray *pids = g_ptr_array_new();
	g_autoptr(GDir) d = g_dir_open("/proc", 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));) {
		if (!g_ascii_isdigit(*n))
			continue;
		g_autofree char *dir = g_build_filename("/proc", n, NULL), *comm_file = g_build_filename(dir, "comm", NULL);
		g_autofree char *comm = NULL;
		struct stat st;
		if (stat(dir, &st) || st.st_uid != getuid() || !g_file_get_contents(comm_file, &comm, NULL, NULL))
			continue;
		if (!strcmp(g_strstrip(comm), name))
			g_ptr_array_add(pids, GINT_TO_POINTER(atoi(n)));
	}
	return pids;
}

void signal_mine(const char *name, int sig)
{
	g_autoptr(GPtrArray) pids = my_processes(name);
	for (guint i = 0; i < pids->len; i++)
		kill(GPOINTER_TO_INT(pids->pdata[i]), sig);
}

/* ---- pkexec ---- */

typedef struct {
	HelperDone done;
	gpointer data;
} Job;

static void on_finished(GObject *o, GAsyncResult *res, gpointer u)
{
	Job *job = u;
	GSubprocess *p = G_SUBPROCESS(o);
	settings_lock_refresh();   /* (polkit may now keep a password given for the pane: its lock opens) */
	g_autoptr(GBytes) out = NULL, errb = NULL;
	g_autoptr(GError) e = NULL;
	gboolean ran = g_subprocess_communicate_finish(p, res, &out, &errb, &e);
	int status = ran && g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : -1;
	g_autofree char *text = NULL;
	if (errb) {
		gsize n;
		const char *d = g_bytes_get_data(errb, &n);
		text = g_strstrip(g_strndup(d ? d : "", n));
	}
	if (status == 0) {
		job->done(TRUE, NULL, job->data);
	} else if (status == 126) {
		/* pkexec: the password window was closed. Nothing to say. */
		job->done(FALSE, NULL, job->data);
	} else if (status == 127) {
		job->done(FALSE, "You aren't allowed to change this setting. An administrator of this Mac can.", job->data);
	} else {
		const char *why = text && *text ? text : e ? e->message : "It stopped without saying why.";
		/* The helper's messages start "g4-settings-helper: ": the part after is for people. */
		const char *colon = g_str_has_prefix(why, "g4-settings-helper: ") ? why + strlen("g4-settings-helper: ") : why;
		job->done(FALSE, colon, job->data);
	}
	g_free(job);
}

void run_privileged(const char *const *argv, GBytes *input, HelperDone done, gpointer data)
{
	g_autoptr(GPtrArray) a = g_ptr_array_new();
	g_ptr_array_add(a, (gpointer) "pkexec");
	for (const char *const *p = argv; *p; p++)
		g_ptr_array_add(a, (gpointer)*p);
	g_ptr_array_add(a, NULL);
	g_autoptr(GError) e = NULL;
	GSubprocess *p = g_subprocess_newv((const char *const *)a->pdata,
					   G_SUBPROCESS_FLAGS_STDERR_PIPE | G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
					   (input ? G_SUBPROCESS_FLAGS_STDIN_PIPE : G_SUBPROCESS_FLAGS_NONE), &e);
	if (!p) {
		done(FALSE, e->message, data);
		return;
	}
	Job *job = g_new0(Job, 1);
	job->done = done;
	job->data = data;
	g_subprocess_communicate_async(p, input, NULL, on_finished, job);
	g_object_unref(p);
}

void run_helper(const char *const *args, GBytes *input, HelperDone done, gpointer data)
{
	g_autoptr(GPtrArray) a = g_ptr_array_new();
	g_ptr_array_add(a, (gpointer)HELPER);
	for (const char *const *p = args; *p; p++)
		g_ptr_array_add(a, (gpointer)*p);
	g_ptr_array_add(a, NULL);
	run_privileged((const char *const *)a->pdata, input, done, data);
}

/* ---- The menu bar ---- */

static void root_string(const char *atom, const char *value)
{
	GdkDisplay *gd = gdk_display_get_default();
	if (!GDK_IS_X11_DISPLAY(gd))
		return;
	Display *d = GDK_DISPLAY_XDISPLAY(gd);
	XChangeProperty(d, DefaultRootWindow(d), XInternAtom(d, atom, False), XA_STRING, 8, PropModeReplace,
			(const unsigned char *)value, (int)strlen(value));
	XFlush(d);
}

void shell_open(const char *what) { root_string("_G4_OPEN", what); }
void shell_wallpaper(const char *file) { root_string("_G4_WALLPAPER", file); }

char *say_duration(int s)
{
	if (s < 60)
		return g_strdup_printf("%d second%s", s, s == 1 ? "" : "s");
	if (s < 3600 || s % 3600)
		return g_strdup_printf("%d minute%s", s / 60, s / 60 == 1 ? "" : "s");
	return g_strdup_printf("%d hour%s", s / 3600, s / 3600 == 1 ? "" : "s");
}
