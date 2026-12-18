/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Mail's start: the application (one per session: a second g4-mail hands its command
 * line to the first), its settings, the look in light and dark, and helpers the
 * windows share.
 *
 *   g4-mail                         the mail window
 *   g4-mail mailto:ann@example.com?subject=Hi    a new message, filled in
 *   g4-mail --attach FILE...        a new message with these attached (Files' Share)
 *   g4-mail --compose               a new message
 *   g4-mail --preferences           Preferences
 *
 * Everything Mail writes (its cache, settings, attachments opened) is readable only
 * by you: the umask is 077 from the start. */
#include "mail.h"
#include <glib/gstdio.h>
#include <locale.h>
#include <sys/stat.h>

GtkApplication *app;
GKeyFile *settings;
gboolean dark;
static GtkCssProvider *css;

/* ---- Settings: ~/.config/g4linux/mail/settings.conf, group [Mail] ---- */

static char *settings_path(void)
{
	return g_build_filename(dir_config(), "settings.conf", NULL);
}

static void settings_load(void)
{
	settings = g_key_file_new();
	char *p = settings_path();
	g_key_file_load_from_file(settings, p, G_KEY_FILE_NONE, NULL);
	g_free(p);
}

void settings_save(void)
{
	char *p = settings_path();
	gsize n;
	char *d = g_key_file_to_data(settings, &n, NULL);
	g_file_set_contents_full(p, d, n, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
	g_free(d);
	g_free(p);
}

int setting_int(const char *key, int def)
{
	static GMutex m;   /* (the idler reads one from its thread) */
	g_mutex_lock(&m);
	GError *e = NULL;
	int v = settings ? g_key_file_get_integer(settings, "Mail", key, &e) : def;
	if (e || !settings) {
		v = def;
		g_clear_error(&e);
	}
	g_mutex_unlock(&m);
	return v;
}

gboolean setting_bool(const char *key, gboolean def)
{
	GError *e = NULL;
	gboolean v = g_key_file_get_boolean(settings, "Mail", key, &e);
	if (e) {
		g_error_free(e);
		return def;
	}
	return v;
}

char *setting_str(const char *key, const char *def)
{
	char *v = g_key_file_get_string(settings, "Mail", key, NULL);
	return v ? v : g_strdup(def);
}

void set_setting_int(const char *key, int v)
{
	g_key_file_set_integer(settings, "Mail", key, v);
	settings_save();
}

void set_setting_bool(const char *key, gboolean v)
{
	g_key_file_set_boolean(settings, "Mail", key, v);
	settings_save();
}

void set_setting_str(const char *key, const char *v)
{
	g_key_file_set_string(settings, "Mail", key, v ? v : "");
	settings_save();
}

/* ---- The look, after Mail in Mac OS X 10.15: a light grey toolbar and favourites
 * bar, a frosted-grey sidebar, a white list and message; or the same in dark. ---- */

#define CSS_COMMON \
	".g4mail label, .g4mail entry, .g4mail button, .g4mail treeview, .g4mail textview, .g4mail menuitem," \
	" .g4mail-aux label, .g4mail-aux entry, .g4mail-aux button, .g4mail-aux textview, .g4mail-aux treeview" \
	" { font-family: Inter; font-size: 13px; }" \
	".g4mail .toolbar { padding: 7px 10px 7px; }" \
	".g4mail .toolbar button, .g4mail-aux .toolbar button { min-height: 24px; min-width: 30px; padding: 0 9px; border-radius: 5px;" \
	"  outline: none; box-shadow: 0 1px rgba(0,0,0,.05); }" \
	".g4mail .linked > button { border-radius: 0; border-right-width: 0; }" \
	".g4mail .linked > button:first-child { border-radius: 5px 0 0 5px; }" \
	".g4mail .linked > button:last-child { border-radius: 0 5px 5px 0; border-right-width: 1px; }" \
	".g4mail .toolbar entry { min-height: 24px; border-radius: 6px; padding: 0 6px; }" \
	".g4mail .favbar { padding: 3px 10px; }" \
	".g4mail .favbar button { border: none; background: none; box-shadow: none; padding: 1px 9px; min-height: 20px; border-radius: 5px; }" \
	".g4mail .favbar button label { font-size: 13px; }" \
	".g4mail .sidebar-head { font-size: 11px; font-weight: 700; padding: 10px 14px 2px; }" \
	".g4mail .sortbar { padding: 4px 8px 4px 20px; min-height: 22px; }" \
	".g4mail .sortbar button { border: none; background: none; box-shadow: none; padding: 0 4px; min-height: 18px; }" \
	".g4mail .sortbar button label { font-weight: 600; }" \
	".g4mail .status { font-size: 11px; padding: 4px 12px 6px; }" \
	".g4mail .viewer-head { padding: 18px 22px 12px 28px; }" \
	".g4mail .sender { font-size: 18px; font-weight: 600; }" \
	".g4mail .subject { font-size: 14px; }" \
	".g4mail .meta, .g4mail .date { font-size: 12px; }" \
	".g4mail .details { padding: 0; border: none; background: none; box-shadow: none; min-height: 0; }" \
	".g4mail .details label { font-size: 13px; }" \
	".g4mail .banner { padding: 6px 28px; }" \
	".g4mail .banner button { min-height: 20px; padding: 0 10px; border-radius: 5px; }" \
	".g4mail .chip { padding: 4px 8px; border-radius: 6px; border: 1px solid transparent; background: none; box-shadow: none; }" \
	".g4mail .chip label { font-size: 12px; }" \
	".g4mail .thread { padding: 3px 28px; }" \
	".g4mail .thread button { border: none; background: none; box-shadow: none; padding: 2px 6px; border-radius: 5px; }" \
	".g4mail .empty { font-size: 22px; }" \
	".g4mail paned > separator { min-width: 1px; min-height: 1px; }" \
	".g4mail textview.body text { font-family: Inter; font-size: 14px; }" \
	".g4mail-aux .field-label { padding-left: 14px; }" \
	".g4mail-aux .field entry { border: none; background: none; box-shadow: none; padding: 0 4px; min-height: 30px; }" \
	".g4mail-aux .field { border-bottom: 1px solid; padding: 0 14px 0 0; }" \
	".g4mail-aux textview.compose text { font-family: Inter; font-size: 14px; }" \
	".g4mail-aux .prefbar { padding: 4px 8px 0; }" \
	".g4mail-aux .prefbar button { border: none; background: none; box-shadow: none; padding: 4px 6px 3px; border-radius: 6px; min-width: 70px; }" \
	".g4mail-aux .prefbar button label { font-size: 12px; }" \
	".g4mail-aux .form { padding: 18px 26px; }" \
	".g4mail-aux .caption { }" \
	".g4mail-aux .note { font-size: 12px; }" \
	".g4mail-aux .big { font-size: 15px; font-weight: 600; }" \
	".g4mail-aux .mono { font-family: \"JetBrains Mono\", monospace; font-size: 11px; }" \
	".g4mail-aux list row { padding: 6px 10px; }" \
	".g4mail-aux .provider { padding: 5px 12px; }" \
	".g4mail-aux .provider label { font-size: 15px; }" \
	".g4mail-aux .app-password { padding-bottom: 6px; }"

/* The colours are the theme's (g4_*), so Mail is Light or Dark, with the accent, as
 * System Settings' General pane says, and changes with it. */
static const char *CSS_COLOURS =
	"window.g4mail, window.g4mail-aux, .g4mail-aux dialog { background-color: @g4_window; color: @g4_text; }"
	".g4mail label, .g4mail-aux label { color: @g4_text; }"
	".g4mail-aux label.problem { color: @g4_destructive; }"
	".g4mail .toolbar, .g4mail-aux .toolbar { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; }"
	".g4mail .toolbar button, .g4mail-aux .toolbar button { background-image: linear-gradient(@g4_control, shade(@g4_control, 0.96)); border: 1px solid @g4_border;"
	"  color: @g4_text_secondary; }"
	".g4mail .toolbar button:hover, .g4mail-aux .toolbar button:hover { background-image: linear-gradient(@g4_control_hover, shade(@g4_control_hover, 0.96)); }"
	".g4mail .toolbar button:active, .g4mail .toolbar button:checked { background-image: linear-gradient(@g4_control_active, shade(@g4_control_active, 1.03)); color: @g4_text; }"
	".g4mail .toolbar button:disabled, .g4mail-aux .toolbar button:disabled { color: @g4_text_disabled; background-image: linear-gradient(@g4_control_disabled, @g4_control_disabled); }"
	".g4mail .toolbar entry { background: @g4_content; border: 1px solid @g4_border; box-shadow: inset 0 1px rgba(0,0,0,.04); color: @g4_text; }"
	".g4mail .toolbar entry:focus { border-color: @g4_accent; box-shadow: 0 0 0 3px alpha(@g4_accent, .28); }"
	".g4mail .favbar { background-color: mix(@g4_toolbar_bottom, @g4_sidebar, 0.5); border-bottom: 1px solid @g4_toolbar_line; }"
	".g4mail .favbar button label { color: @g4_text; }"
	".g4mail .favbar button:hover { background-color: @g4_hover; }"
	".g4mail .favbar button:checked { background-color: alpha(@g4_text, .12); }"
	".g4mail .favbar button:checked label { color: @g4_text; }"
	".g4mail .sidebar, .g4mail .sidebar treeview, .g4mail .sidebar viewport { background-color: @g4_sidebar; }"
	".g4mail .sidebar { border-right: 1px solid @g4_separator; }"
	".g4mail .sidebar-head, .g4mail .status { color: @g4_text_secondary; }"
	".g4mail .listcol, .g4mail .listcol treeview { background-color: @g4_content; }"
	".g4mail .listcol { border-right: 1px solid @g4_separator; }"
	".g4mail .sortbar { background-color: @g4_header; border-bottom: 1px solid @g4_separator; }"
	".g4mail .sortbar button label { color: @g4_text; }"
	".g4mail .sortbar button { color: @g4_text_secondary; }"
	".g4mail treeview.view:selected { background-color: transparent; }"
	".g4mail .viewer, .g4mail .viewer textview, .g4mail .viewer textview text, .g4mail .viewer viewport { background-color: @g4_content; color: @g4_text; }"
	".g4mail .viewer-head { border-bottom: 1px solid @g4_separator; }"
	".g4mail .date, .g4mail .meta, .g4mail .empty { color: @g4_text_secondary; }"
	".g4mail .details label { color: @g4_link; }"
	".g4mail .banner { background-color: mix(@g4_content, @g4_window, 0.5); border-bottom: 1px solid @g4_separator; }"
	".g4mail .banner label { color: @g4_text_secondary; }"
	".g4mail .chip:hover { background-color: @g4_hover; border-color: @g4_separator; }"
	".g4mail .thread { background-color: mix(@g4_content, @g4_window, 0.3); border-bottom: 1px solid @g4_separator; }"
	".g4mail .thread button:hover { background-color: @g4_hover; }"
	".g4mail .viewer button.details, .g4mail .viewer button.chip, .g4mail .viewer .thread button {"
	"  background-image: none; background-color: transparent; border-color: transparent; box-shadow: none; }"
	".g4mail .viewer button.chip:hover, .g4mail .viewer .thread button:hover { background-color: @g4_hover; }"
	".g4mail paned > separator { background-color: @g4_separator; }"
	".g4mail-aux .field { border-color: @g4_separator; }"
	".g4mail-aux .field-label { color: @g4_text_secondary; }"
	".g4mail-aux .field entry { color: @g4_text; }"
	".g4mail-aux .compose-body, .g4mail-aux textview.compose, .g4mail-aux textview.compose text { background-color: @g4_content; color: @g4_text; }"
	".g4mail-aux .fields { background-color: @g4_content; }"
	".g4mail-aux .prefbar { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; }"
	".g4mail-aux .prefbar button:checked { background-color: alpha(@g4_text, .09); }"
	".g4mail-aux .note { color: @g4_text_secondary; }";

/* Is the theme dark now? (Its window colour, darker than half grey.) Mail's own
 * drawing (the list's rows, quoted text, icons) asks. */
static gboolean theme_is_dark(void)
{
	GtkWidgetPath *path = gtk_widget_path_new();
	gtk_widget_path_append_type(path, GTK_TYPE_WINDOW);
	GtkStyleContext *sc = gtk_style_context_new();
	gtk_style_context_set_path(sc, path);
	gtk_style_context_set_screen(sc, gdk_screen_get_default());
	GdkRGBA c;
	gboolean d = gtk_style_context_lookup_color(sc, "theme_bg_color", &c) && 0.299 * c.red + 0.587 * c.green + 0.114 * c.blue < 0.5;
	g_object_unref(sc);
	gtk_widget_path_unref(path);
	return d;
}

static gboolean restyle_later(gpointer u)
{
	(void)u;
	dark = theme_is_dark();
	if (main_window)
		window_refresh_list();
	return G_SOURCE_REMOVE;
}

static void on_theme_changed(GObject *o, GParamSpec *p, gpointer u)
{
	(void)o;
	(void)p;
	(void)u;
	/* (once GTK has read the new theme) */
	g_idle_add(restyle_later, NULL);
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win. */
static void g4_colour_fallback(void)
{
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

void apply_appearance(void)
{
	if (!css) {
		css = gtk_css_provider_new();
		g4_colour_fallback();
		char *all = g_strconcat(CSS_COMMON, CSS_COLOURS, NULL);
		gtk_css_provider_load_from_data(css, all, -1, NULL);
		g_free(all);
		gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
							  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
		g_signal_connect(gtk_settings_get_default(), "notify::gtk-theme-name", G_CALLBACK(on_theme_changed), NULL);
		g_signal_connect(gtk_settings_get_default(), "notify::gtk-color-scheme", G_CALLBACK(on_theme_changed), NULL);   /* (a switch, by libg4-appearance) */
	}
	dark = theme_is_dark();
}

/* ---- Helpers ---- */

void open_uri(GtkWindow *parent, const char *uri)
{
	GError *e = NULL;
	if (g_str_has_prefix(uri, "mailto:")) {
		compose_new(window_current_account(), uri, NULL);
		return;
	}
	if (!g_app_info_launch_default_for_uri(uri, NULL, &e)) {
		message_dialog(parent, GTK_MESSAGE_WARNING, "Mail couldn’t open the link.", e->message);
		g_error_free(e);
	}
}

GtkWidget *message_dialog(GtkWindow *parent, GtkMessageType type, const char *primary, const char *secondary)
{
	GtkWidget *d = gtk_message_dialog_new(parent, parent ? GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT : 0, type,
					      GTK_BUTTONS_OK, "%s", primary);
	if (secondary)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", secondary);
	gtk_window_set_title(GTK_WINDOW(d), APP_NAME);
	g_signal_connect(d, "response", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_widget_show(d);
	return d;
}

/* ---- Starting ---- */

static Account *default_account(void)
{
	char *id = setting_str("default-account", "");
	Account *a = account_by_id(id);
	g_free(id);
	if (!a && accounts->len)
		a = accounts->pdata[0];
	return a;
}

static int on_command_line(GApplication *ga, GApplicationCommandLine *cl, gpointer u)
{
	(void)ga;
	(void)u;
	int argc;
	gchar **argv = g_application_command_line_get_arguments(cl, &argc);
	gboolean compose = FALSE, prefs = FALSE;
	char *mailto = NULL;
	GPtrArray *attach = g_ptr_array_new_with_free_func(g_free);
	for (int i = 1; i < argc; i++) {
		const char *s = argv[i];
		if (!strcmp(s, "--attach")) {
			compose = TRUE;
			for (i++; i < argc && strncmp(argv[i], "--", 2); i++) {
				GFile *f = g_application_command_line_create_file_for_arg(cl, argv[i]);
				char *p = g_file_get_path(f);
				if (p)
					g_ptr_array_add(attach, p);
				g_object_unref(f);
			}
			i--;
		} else if (!strcmp(s, "--compose")) {
			compose = TRUE;
		} else if (!strcmp(s, "--preferences")) {
			prefs = TRUE;
		} else if (!strcmp(s, "--version")) {
			g_application_command_line_print(cl, "Mail (G4 Linux) %s\n", MAIL_VERSION);
			g_strfreev(argv);
			g_ptr_array_free(attach, TRUE);
			return 0;
		} else if (!strcmp(s, "--help") || !strcmp(s, "-h")) {
			g_application_command_line_print(cl, "Usage: g4-mail [mailto:URI] [--attach FILE...] [--compose] [--preferences]\n");
			g_strfreev(argv);
			g_ptr_array_free(attach, TRUE);
			return 0;
		} else if (str_ncase_has_prefix(s, "mailto:")) {
			g_free(mailto);
			mailto = g_strdup(s);
			compose = TRUE;
		} else {
			g_application_command_line_printerr(cl, "g4-mail: unknown option %s\n", s);
		}
	}
	if (!main_window)
		window_new();
	if (compose) {
		g_ptr_array_add(attach, NULL);
		compose_new(default_account(), mailto, attach->len > 1 ? (char **)attach->pdata : NULL);
	} else if (prefs) {
		prefs_show(0);
	} else {
		gtk_window_present(main_window);
	}
	g_free(mailto);
	g_ptr_array_free(attach, TRUE);
	g_strfreev(argv);
	return 0;
}

static void on_startup(GApplication *ga, gpointer u)
{
	(void)ga;
	(void)u;
	g_set_application_name(APP_NAME);
	gdk_set_program_class(APP_NAME);
	settings_load();
	apply_appearance();
	window_menus_install();
	accounts_load();
	notify_init();
	for (guint i = 0; i < accounts->len; i++)
		sync_start(accounts->pdata[i]);
}

static void on_shutdown(GApplication *ga, gpointer u)
{
	(void)ga;
	(void)u;
	for (guint i = 0; i < accounts->len; i++)
		sync_stop(accounts->pdata[i]);
	notify_badge(0);
	/* attachments opened this session go with it */
	char *cmd = g_strdup_printf("%s", dir_runtime());
	GDir *d = g_dir_open(cmd, 0, NULL);
	const char *n;
	while (d && (n = g_dir_read_name(d))) {
		char *sub = g_build_filename(cmd, n, NULL);
		GDir *dd = g_dir_open(sub, 0, NULL);
		const char *f;
		while (dd && (f = g_dir_read_name(dd))) {
			char *p = g_build_filename(sub, f, NULL);
			g_unlink(p);
			g_free(p);
		}
		if (dd)
			g_dir_close(dd);
		g_rmdir(sub);
		g_free(sub);
	}
	if (d)
		g_dir_close(d);
	g_free(cmd);
}

int main(int argc, char **argv)
{
	umask(077);
	setlocale(LC_ALL, "");
	mail_debug = g_getenv("G4_MAIL_DEBUG") != NULL;
	gdk_set_allowed_backends("x11");
	/* WM_CLASS ("g4-mail", "Mail"): the menu bar and the Dock know it by that */
	g_set_prgname("g4-mail");
	gdk_set_program_class(APP_NAME);
	GApplicationFlags flags = G_APPLICATION_HANDLES_COMMAND_LINE;
	if (g_getenv("G4_MAIL_NO_UNIQUE"))
		flags |= G_APPLICATION_NON_UNIQUE;
	app = gtk_application_new(APP_ID, flags);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);
	g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
