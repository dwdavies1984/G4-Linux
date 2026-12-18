/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Lock Screen: when the password is asked for, the lid, and the screen saver, from
 * those in /usr/libexec/g4linux/savers (NAME and NAME.saver, SAVERS.md in g4-lock's
 * source), with a preview: the saver itself, running in a little window of the pane
 * as it would in the lock screen's (its --window), at the lowest priority.
 *
 * All in ~/.config/g4linux/lock, which g4-lock reads again whenever it changes. A new
 * file starts empty but for a comment: g4-lock's own defaults hold for anything not
 * set (on the live disc, where there's no password, that's never locking by itself). */
#define _GNU_SOURCE
#include "settings.h"

#include <gdk/gdkx.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#define LOCK_HEADER \
	"# The lock screen and screen saver (g4-lock), from System Settings. What each\n" \
	"# setting does: /usr/share/g4linux/lock.conf. Times may say their unit: 30s, 5m, 1h.\n"

KvFile *lock_file(void)
{
	g_autofree char *f = config_path("lock");
	return kv_load(f, LOCK_HEADER);
}

int lock_seconds(KvFile *kv, const char *key, int unit, int fallback)
{
	const char *v = kv_get(kv, key);
	if (!v || !*v)
		return fallback;
	if (!g_ascii_strcasecmp(v, "never") || !g_ascii_strcasecmp(v, "off") || !g_ascii_strcasecmp(v, "no"))
		return -1;
	char *end;
	double d = g_ascii_strtod(v, &end);
	if (end == v || d < 0)
		return fallback;
	while (g_ascii_isspace(*end))
		end++;
	int k = *end == 's' || *end == 'S' ? 1 : *end == 'm' || *end == 'M' ? 60 : *end == 'h' || *end == 'H' ? 3600 : unit;
	return (int)MIN(d * k + .5, 7 * 86400);
}

/* ---- Require the password ---- */

static const int pass_after[] = {0, 5, 60, 300, 900, 3600, -1};
static const char *pass_labels[] = {"Immediately", "After 5 seconds", "After 1 minute", "After 5 minutes",
				    "After 15 minutes", "After 1 hour", "Never", NULL};

static void on_password(GtkComboBox *c, gpointer u)
{
	(void)u;
	int i = gtk_combo_box_get_active(c);
	if (i < 0)
		return;
	g_autoptr(KvFile) kv = lock_file();
	if (pass_after[i] < 0)
		kv_set(kv, "require-password", "never");
	else
		kv_set_int(kv, "require-password", pass_after[i]);
	kv_save(kv);
}

GtkWidget *password_combo_new(void)
{
	GtkWidget *c = combo_new(pass_labels, -1, NULL, NULL);
	g_signal_connect(c, "changed", G_CALLBACK(on_password), NULL);
	return c;
}

void password_combo_fill(GtkWidget *c)
{
	g_autoptr(KvFile) kv = lock_file();
	int s = lock_seconds(kv, "require-password", 1, live_cd() ? -1 : 0);
	int best = 0;
	for (int i = 0; i < (int)G_N_ELEMENTS(pass_after); i++)
		if (s < 0 ? pass_after[i] < 0 : pass_after[i] >= 0 && abs(pass_after[i] - s) < abs(pass_after[best] - s))
			best = i;
	block_signals(c, on_password, TRUE);
	gtk_combo_box_set_active(GTK_COMBO_BOX(c), best);
	block_signals(c, on_password, FALSE);
	/* The live disc's account has no password to ask for. */
	gtk_widget_set_sensitive(c, !live_cd());
	if (live_cd())
		gtk_widget_set_tooltip_text(c, "On the live disc there's no password, so the screen isn't locked by itself.");
}

/* ---- The savers ---- */

typedef struct {
	char *name;             /* the program's: "drift" */
	char *title, *comment;
	gboolean opengl;
} Saver;

static GPtrArray *savers;
static GtkWidget *saver_list, *preview, *preview_note, *start_combo, *battery_switch, *lock_pass, *lid_switch;
static Window preview_win;
static GPid preview_pid;
static guint preview_watch, preview_start;
static gboolean filling;

static void saver_free(Saver *s)
{
	g_free(s->name);
	g_free(s->title);
	g_free(s->comment);
	g_free(s);
}

static gboolean plain_name(const char *n)
{
	if (!*n || strlen(n) > 31)
		return FALSE;
	for (const char *c = n; *c; c++)
		if (!g_ascii_islower(*c) && !g_ascii_isdigit(*c) && *c != '-' && *c != '_')
			return FALSE;
	return TRUE;
}

static char *saver_dir(void) { return sys_path(SAVERS); }

/* (g_ptr_array_sort hands over pointers to the strings.) */
static int by_name(gconstpointer a, gconstpointer b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Each NAME.saver beside an executable NAME; "blank" first, which needs neither. */
static void read_savers(void)
{
	if (savers)
		g_ptr_array_unref(savers);
	savers = g_ptr_array_new_with_free_func((GDestroyNotify)saver_free);
	Saver *b = g_new0(Saver, 1);
	b->name = g_strdup("blank");
	b->title = g_strdup("Black screen");
	b->comment = g_strdup("No screen saver: the screen just goes black.");
	g_ptr_array_add(savers, b);
	g_autofree char *dir = saver_dir();
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	g_autoptr(GPtrArray) found = g_ptr_array_new_with_free_func(g_free);
	for (const char *n; d && (n = g_dir_read_name(d));)
		if (g_str_has_suffix(n, ".saver"))
			g_ptr_array_add(found, g_strndup(n, strlen(n) - 6));
	g_ptr_array_sort(found, by_name);
	for (guint i = 0; i < found->len; i++) {
		const char *name = found->pdata[i];
		g_autofree char *prog = g_build_filename(dir, name, NULL), *desc = g_strconcat(prog, ".saver", NULL);
		g_autoptr(GKeyFile) k = g_key_file_new();
		if (!plain_name(name) || !strcmp(name, "blank") || !g_file_test(prog, G_FILE_TEST_IS_EXECUTABLE) ||
		    !g_key_file_load_from_file(k, desc, G_KEY_FILE_NONE, NULL))
			continue;
		Saver *s = g_new0(Saver, 1);
		s->name = g_strdup(name);
		s->title = g_key_file_get_locale_string(k, "Saver", "Name", NULL, NULL);
		if (!s->title)
			s->title = g_strdup(name);
		s->comment = g_key_file_get_locale_string(k, "Saver", "Comment", NULL, NULL);
		g_autofree char *gl = g_key_file_get_string(k, "Saver", "OpenGL", NULL);
		s->opengl = gl && kv_yes(gl);
		g_ptr_array_add(savers, s);
	}
}

/* ---- The preview: the saver drawing into a window of ours, inside the pane ---- */

static Display *xdpy(void) { return GDK_DISPLAY_XDISPLAY(gdk_display_get_default()); }

static void preview_stop(void)
{
	if (preview_start) {
		g_source_remove(preview_start);
		preview_start = 0;
	}
	if (preview_watch) {
		g_source_remove(preview_watch);
		preview_watch = 0;
	}
	if (preview_pid > 0) {
		/* Its whole process group, as g4-lock stops a saver. */
		kill(-preview_pid, SIGTERM);
		kill(preview_pid, SIGCONT);
		for (int i = 0; i < 20 && waitpid(preview_pid, NULL, WNOHANG) == 0; i++)
			g_usleep(25000);
		if (waitpid(preview_pid, NULL, WNOHANG) == 0) {
			kill(-preview_pid, SIGKILL);
			waitpid(preview_pid, NULL, 0);
		}
		g_spawn_close_pid(preview_pid);
		preview_pid = 0;
	}
	if (preview_win) {
		XDestroyWindow(xdpy(), preview_win);
		XFlush(xdpy());
		preview_win = 0;
	}
}

static void on_saver_exit(GPid pid, int status, gpointer u)
{
	(void)u;
	g_spawn_close_pid(pid);
	if (pid != preview_pid)
		return;
	preview_pid = 0;
	preview_watch = 0;
	if (preview_win) {
		XDestroyWindow(xdpy(), preview_win);
		preview_win = 0;
	}
	/* 3: "I can't run here" (no 3D, say). */
	if (WIFEXITED(status) && WEXITSTATUS(status) == 3)
		gtk_label_set_text(GTK_LABEL(preview_note), "This screen saver can't run here (it needs 3D graphics): the screen goes black instead.");
	gtk_widget_queue_draw(preview);
}

static void child_setup(gpointer u)
{
	(void)u;
	setpgid(0, 0);
	if (nice(19) == -1) {
		/* (Never mind: it's only a preview.) */
	}
}

static const Saver *chosen_saver(void)
{
	GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(saver_list));
	return row ? g_object_get_data(G_OBJECT(row), "saver") : NULL;
}

static gboolean preview_run(gpointer u)
{
	(void)u;
	preview_start = 0;
	preview_stop();
	gtk_label_set_text(GTK_LABEL(preview_note), "");
	const Saver *s = chosen_saver();
	GdkWindow *gw = gtk_widget_get_window(preview);
	if (!s || !gw || !gtk_widget_get_mapped(preview) || !strcmp(s->name, "blank")) {
		gtk_widget_queue_draw(preview);
		return G_SOURCE_REMOVE;
	}
	gdk_window_ensure_native(gw);
	int w = gtk_widget_get_allocated_width(preview), h = gtk_widget_get_allocated_height(preview);
	Display *d = xdpy();
	preview_win = XCreateSimpleWindow(d, GDK_WINDOW_XID(gw), 0, 0, (unsigned)w, (unsigned)h, 0, 0, BlackPixel(d, DefaultScreen(d)));
	XMapWindow(d, preview_win);
	XSync(d, False);
	g_autofree char *dir = saver_dir(), *prog = g_build_filename(dir, s->name, NULL);
	char id[32];
	g_snprintf(id, sizeof id, "0x%lx", preview_win);
	char *argv[] = {prog, "--window", id, NULL};
	/* Its own settings, as g4-lock passes them: drift.speed=2 becomes G4_SAVER_SPEED=2. */
	g_auto(GStrv) env = g_get_environ();
	env = g_environ_setenv(env, "G4_SAVER_WINDOW", id, TRUE);
	env = g_environ_setenv(env, "G4_SAVER_PREVIEW", "1", TRUE);
	g_autofree char *lf = config_path("lock"), *text = NULL;
	if (g_file_get_contents(lf, &text, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
		g_autofree char *prefix = g_strconcat(s->name, ".", NULL);
		for (char **l = lines; *l; l++) {
			char *line = g_strstrip(*l), *eq = strchr(line, '=');
			if (!eq || !g_str_has_prefix(line, prefix))
				continue;
			*eq = 0;
			g_autofree char *key = g_ascii_strup(g_strstrip(line + strlen(prefix)), -1);
			g_strdelimit(key, "-", '_');
			g_autofree char *var = g_strconcat("G4_SAVER_", key, NULL);
			env = g_environ_setenv(env, var, g_strstrip(eq + 1), TRUE);
		}
	}
	g_autoptr(GError) e = NULL;
	if (!g_spawn_async(NULL, argv, env, G_SPAWN_DO_NOT_REAP_CHILD, child_setup, NULL, &preview_pid, &e)) {
		gtk_label_set_text(GTK_LABEL(preview_note), e->message);
		preview_pid = 0;
		XDestroyWindow(d, preview_win);
		preview_win = 0;
	} else {
		preview_watch = g_child_watch_add(preview_pid, on_saver_exit, NULL);
	}
	return G_SOURCE_REMOVE;
}

static void preview_soon(void)
{
	if (preview_start)
		g_source_remove(preview_start);
	preview_start = g_timeout_add(150, preview_run, NULL);
}

static gboolean on_preview_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_paint(cr);
	const Saver *s = chosen_saver();
	if (!preview_win && s && !strcmp(s->name, "blank")) {
		PangoLayout *l = gtk_widget_create_pango_layout(w, "The screen goes black");
		int tw, th;
		pango_layout_get_pixel_size(l, &tw, &th);
		cairo_set_source_rgba(cr, 1, 1, 1, .45);
		cairo_move_to(cr, (gtk_widget_get_allocated_width(w) - tw) / 2.0, (gtk_widget_get_allocated_height(w) - th) / 2.0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	return TRUE;
}

static void on_preview_size(GtkWidget *w, GdkRectangle *a, gpointer u)
{
	(void)w; (void)u;
	if (preview_win) {
		XResizeWindow(xdpy(), preview_win, (unsigned)a->width, (unsigned)a->height);
		XFlush(xdpy());
	}
}

static void on_preview_map(GtkWidget *w, gpointer u) { (void)w; (void)u; preview_soon(); }
static void on_preview_unmap(GtkWidget *w, gpointer u) { (void)w; (void)u; preview_stop(); }

/* ---- Choosing ---- */

static void on_saver(GtkListBox *l, GtkListBoxRow *row, gpointer u)
{
	(void)l; (void)u;
	if (!row)
		return;
	if (!filling) {
		const Saver *s = g_object_get_data(G_OBJECT(row), "saver");
		g_autoptr(KvFile) kv = lock_file();
		kv_set(kv, "saver", s->name);
		kv_save(kv);
	}
	preview_soon();
}

static const int start_after[] = {0, 1, 2, 5, 10, 20, 30, 60};
static const char *start_labels[] = {"Never", "After 1 minute", "After 2 minutes", "After 5 minutes", "After 10 minutes",
				     "After 20 minutes", "After 30 minutes", "After 1 hour", NULL};

static void on_start(GtkComboBox *c, gpointer u)
{
	(void)u;
	int i = gtk_combo_box_get_active(c);
	if (filling || i < 0)
		return;
	g_autoptr(KvFile) kv = lock_file();
	kv_set_int(kv, "screen-saver", start_after[i]);
	kv_save(kv);
}

static void on_switch(GObject *o, GParamSpec *ps, gpointer key)
{
	(void)ps;
	if (filling)
		return;
	g_autoptr(KvFile) kv = lock_file();
	kv_set_bool(kv, key, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(o)));
	kv_save(kv);
}

static void on_lock_now(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	const char *argv[] = {"g4-lock", "--now", NULL};
	spawn(argv);
}

static void fill_list(void)
{
	filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(saver_list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	read_savers();
	g_autoptr(KvFile) kv = lock_file();
	const char *want = kv_get(kv, "saver");
	if (!want)
		want = "drift";
	GtkListBoxRow *pick = NULL;
	for (guint i = 0; i < savers->len; i++) {
		Saver *s = savers->pdata[i];
		GtkWidget *row = gtk_list_box_row_new(), *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
		GtkWidget *t = gtk_label_new(s->title);
		gtk_label_set_xalign(GTK_LABEL(t), 0);
		gtk_box_pack_start(GTK_BOX(box), t, FALSE, FALSE, 0);
		if (s->comment) {
			GtkWidget *c = note_new(s->comment);
			gtk_label_set_max_width_chars(GTK_LABEL(c), 28);
			gtk_box_pack_start(GTK_BOX(box), c, FALSE, FALSE, 0);
		}
		gtk_container_add(GTK_CONTAINER(row), box);
		g_object_set_data(G_OBJECT(row), "saver", s);
		gtk_container_add(GTK_CONTAINER(saver_list), row);
		if (!strcmp(s->name, want) || !pick)
			pick = GTK_LIST_BOX_ROW(row);
		if (!strcmp(s->name, want))
			pick = GTK_LIST_BOX_ROW(row);
	}
	gtk_widget_show_all(saver_list);
	gtk_list_box_select_row(GTK_LIST_BOX(saver_list), pick);
	filling = FALSE;
}

void lock_shown(void)
{
	fill_list();
	filling = TRUE;
	g_autoptr(KvFile) kv = lock_file();
	int s = lock_seconds(kv, "screen-saver", 60, 0);
	int best = 0;
	for (int i = 0; i < (int)G_N_ELEMENTS(start_after); i++)
		if (s > 0 && abs(start_after[i] * 60 - s) < abs(start_after[best] * 60 - s))
			best = i;
	gtk_combo_box_set_active(GTK_COMBO_BOX(start_combo), s > 0 ? best : 0);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(battery_switch), kv_get_bool(kv, "saver-on-battery", FALSE));
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(lid_switch), kv_get_bool(kv, "lock-on-lid", FALSE));
	filling = FALSE;
	password_combo_fill(lock_pass);
	preview_soon();
}

void lock_hidden(void)
{
	preview_stop();
}

GtkWidget *lock_build(void)
{
	GtkWidget *page = page_new();

	GtkWidget *g = group_new(page, "Screen Saver");
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 180);
	saver_list = gtk_list_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(saver_list), "g4s-list");
	g_signal_connect(saver_list, "row-selected", G_CALLBACK(on_saver), NULL);
	gtk_container_add(GTK_CONTAINER(scroll), saver_list);
	gtk_box_pack_start(GTK_BOX(row), scroll, TRUE, TRUE, 0);
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	preview = gtk_drawing_area_new();
	gtk_widget_set_size_request(preview, 240, 180);    /* the 12-inch's 4:3 */
	gtk_style_context_add_class(gtk_widget_get_style_context(preview), "g4s-preview");
	g_signal_connect(preview, "draw", G_CALLBACK(on_preview_draw), NULL);
	g_signal_connect(preview, "size-allocate", G_CALLBACK(on_preview_size), NULL);
	g_signal_connect(preview, "map", G_CALLBACK(on_preview_map), NULL);
	g_signal_connect(preview, "unmap", G_CALLBACK(on_preview_unmap), NULL);
	gtk_box_pack_start(GTK_BOX(right), preview, FALSE, FALSE, 0);
	preview_note = note_new("");
	gtk_label_set_max_width_chars(GTK_LABEL(preview_note), 34);
	gtk_box_pack_start(GTK_BOX(right), preview_note, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), right, FALSE, FALSE, 0);
	group_add(g, row);
	start_combo = combo_new(start_labels, 0, G_CALLBACK(on_start), NULL);
	group_row(g, "Start the screen saver", start_combo);
	battery_switch = switch_new(FALSE, G_CALLBACK(on_switch), (gpointer) "saver-on-battery");
	group_row(g, "Show it on battery too", battery_switch);
	row_note(page, "On battery the screen just goes black, to save power, unless you choose to show the screen saver too.");

	g = group_new(page, "Lock");
	lock_pass = password_combo_new();
	group_row(g, "Require the password", lock_pass);
	lid_switch = switch_new(FALSE, G_CALLBACK(on_switch), (gpointer) "lock-on-lid");
	group_row(g, "Lock when the lid closes", lid_switch);
	GtkWidget *now = gtk_button_new_with_label("Lock Screen Now");
	g_signal_connect(now, "clicked", G_CALLBACK(on_lock_now), NULL);
	group_row(g, NULL, now);
	row_note(page, "The password is asked for once the screen saver has started or the display has turned off.");
	if (live_cd())
		row_note(page, "On the live disc there's no password, so the screen isn't locked by itself.");
	lock_shown();
	return page;
}
