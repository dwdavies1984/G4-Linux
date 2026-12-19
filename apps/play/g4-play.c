/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-play: a game opened for an emulator that has no window of its own to open it from
 * (Mednafen). An Open window shows the kinds of game file it plays, one filter for each
 * machine, in the folder last used for it (~/.config/g4linux/play.conf); the game chosen
 * starts in it. If the emulator stops at once with an error (a file it can't play, a BIOS it
 * needs), what it said is shown, not nothing.
 *
 *   g4-play --title=NAME --types="Machine:ext,ext;Machine:ext" COMMAND [ARGS...] -- [FILE]
 *
 * A FILE after "--" (Files' Open With, %f) starts at once, without the Open window.
 */
#include <gtk/gtk.h>
#include <string.h>
#include <sys/wait.h>

static const char *title = "Games", *types = "";

static char *conf_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "play.conf", NULL);
}

/* Each extension in either case (a disc's files are often in capitals). */
static void add_ext(GtkFileFilter *f, const char *ext)
{
	char *lo = g_ascii_strdown(ext, -1), *up = g_ascii_strup(ext, -1);
	char *a = g_strdup_printf("*.%s", lo), *b = g_strdup_printf("*.%s", up);
	gtk_file_filter_add_pattern(f, a);
	gtk_file_filter_add_pattern(f, b);
	g_free(lo); g_free(up); g_free(a); g_free(b);
}

static char *choose(void)
{
	GtkWidget *d = gtk_file_chooser_dialog_new(title, NULL, GTK_FILE_CHOOSER_ACTION_OPEN,
		"_Cancel", GTK_RESPONSE_CANCEL, "_Play", GTK_RESPONSE_ACCEPT, NULL);
	GtkFileChooser *fc = GTK_FILE_CHOOSER(d);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	gtk_window_set_default_size(GTK_WINDOW(d), 760, 520);     /* (not the whole of a 1024x768 screen) */
	gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER);
	/* All its games first, then one filter for each machine. */
	GtkFileFilter *all = gtk_file_filter_new();
	char *all_name = g_strdup_printf("All %s games", title);
	gtk_file_filter_set_name(all, all_name);
	gtk_file_chooser_add_filter(fc, all);
	char **machines = g_strsplit(types, ";", -1);
	for (char **m = machines; *m; m++) {
		char *colon = strchr(*m, ':');
		if (!colon) continue;
		*colon = 0;
		GtkFileFilter *f = gtk_file_filter_new();
		gtk_file_filter_set_name(f, *m);
		char **exts = g_strsplit(colon + 1, ",", -1);
		for (char **e = exts; *e; e++) {
			char *x = g_strstrip(*e);
			if (!*x) continue;
			add_ext(f, x);
			add_ext(all, x);
		}
		g_strfreev(exts);
		gtk_file_chooser_add_filter(fc, f);
	}
	g_strfreev(machines);
	GtkFileFilter *any = gtk_file_filter_new();
	gtk_file_filter_set_name(any, "All files");
	gtk_file_filter_add_pattern(any, "*");
	gtk_file_chooser_add_filter(fc, any);
	gtk_file_chooser_set_filter(fc, all);
	/* The folder last used for this emulator. */
	GKeyFile *k = g_key_file_new();
	char *path = conf_path();
	g_key_file_load_from_file(k, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	char *dir = g_key_file_get_string(k, "folders", title, NULL);
	if (dir && g_file_test(dir, G_FILE_TEST_IS_DIR)) gtk_file_chooser_set_current_folder(fc, dir);
	else gtk_file_chooser_set_current_folder(fc, g_get_home_dir());
	char *file = NULL;
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		file = gtk_file_chooser_get_filename(fc);
		char *folder = file ? g_path_get_dirname(file) : NULL;
		if (folder) {
			g_key_file_set_string(k, "folders", title, folder);
			char *parent = g_path_get_dirname(path);
			g_mkdir_with_parents(parent, 0700);
			g_key_file_save_to_file(k, path, NULL);
			g_free(parent);
		}
		g_free(folder);
	}
	gtk_widget_destroy(d);
	while (gtk_events_pending()) gtk_main_iteration();
	g_free(dir); g_free(path); g_free(all_name);
	g_key_file_free(k);
	return file;
}

/* What the emulator said that explains its stopping: its last lines that mention an error,
 * else its last lines. */
static char *explain(const char *out)
{
	char **lines = g_strsplit(out ? out : "", "\n", -1);
	int n = (int)g_strv_length(lines);
	GString *s = g_string_new(NULL);
	int found = 0;
	for (int i = n - 1; i >= 0 && found < 4; i--)
		if (g_strrstr(lines[i], "rror") || g_strrstr(lines[i], "ailed") || g_strrstr(lines[i], "nable")) {
			g_string_prepend(s, "\n"); g_string_prepend(s, g_strstrip(lines[i])); found++;
		}
	for (int i = n - 1; i >= 0 && !found && s->len < 400; i--)
		if (*g_strstrip(lines[i])) { g_string_prepend(s, "\n"); g_string_prepend(s, lines[i]); }
	g_strfreev(lines);
	return g_string_free(s, FALSE);
}

int main(int argc, char **argv)
{
	GError *err = NULL;
	/* Its own options first (by hand: the command's own options, and the "--" before the
	 * file, must pass untouched), then the command, then after "--" the file, if any. */
	int i = 1;
	for (; i < argc; i++) {
		if (g_str_has_prefix(argv[i], "--title=")) title = argv[i] + 8;
		else if (g_str_has_prefix(argv[i], "--types=")) types = argv[i] + 8;
		else break;
	}
	gtk_init(NULL, NULL);
	GPtrArray *cmd = g_ptr_array_new();
	char *file = NULL;
	for (; i < argc && strcmp(argv[i], "--"); i++) g_ptr_array_add(cmd, argv[i]);
	if (i < argc && i + 1 < argc && *argv[i + 1]) file = g_strdup(argv[i + 1]);
	if (cmd->len == 0) {
		g_printerr("usage: g4-play --title=NAME --types=TYPES COMMAND [ARGS...] -- [FILE]\n");
		return 2;
	}
	g_set_application_name(title);
	if (!file) file = choose();
	if (!file) return 0;
	g_ptr_array_add(cmd, file);
	g_ptr_array_add(cmd, NULL);
	/* Run as a child, so what it says when it stops at once can be shown. */
	char *out = NULL;
	int status = 0;
	gint64 t0 = g_get_monotonic_time();
	if (!g_spawn_sync(NULL, (char **)cmd->pdata, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
			  NULL, NULL, &out, NULL, &status, &err)) {
		GtkWidget *m = gtk_message_dialog_new(NULL, 0, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
			"%s couldn't start", title);
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", err->message);
		gtk_dialog_run(GTK_DIALOG(m));
		return 1;
	}
	gboolean quick = g_get_monotonic_time() - t0 < 5 * G_USEC_PER_SEC;
	if (quick && !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
		char *why = explain(out);
		char *base = g_path_get_basename(file);
		GtkWidget *m = gtk_message_dialog_new(NULL, 0, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
			"%s couldn't play “%s”", title, base);
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", why);
		gtk_window_set_title(GTK_WINDOW(m), title);
		gtk_dialog_run(GTK_DIALOG(m));
		g_free(why); g_free(base);
		return 1;
	}
	g_free(out);
	return 0;
}
