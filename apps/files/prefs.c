/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Finder Preferences, as Catalina's (Files > Preferences…, Command-comma, or
 * g4-files --preferences): General, Tags, Sidebar and Advanced along the top. And View
 * Options (Command-J): the Icons view's icon size, grid spacing, text size, label
 * position and previews, and the sort, for a window or the desktop.
 *
 * Everything is in ~/.config/g4linux/files.conf, and takes effect at once in every
 * window (and on the desktop):
 *   [General]   NewWindow=home (recents, computer, desktop, documents, downloads, or a
 *               folder's path), FoldersInTabs=true (Command-double-click: a tab)
 *   [Tags]      Sidebar=, Menu=  the colours shown in the sidebar and the menus (names)
 *   [Sidebar]   Recents= Applications= Desktop= Documents= Downloads= Home= Music=
 *               Pictures= Videos= HardDisks= ExternalDisks= Discs= Servers= Trash= Tags=
 *   [Advanced]  ShowExtensions=true WarnExtension=true WarnEmptyTrash=true
 *               EmptyTrashAfter30Days=false FoldersOnTop=false FoldersOnTopDesktop=false
 *   [Icons]     IconSize=64 GridSpacing=0 TextSize=12 LabelPosition=bottom IconPreview=true
 *               (the Icons view's defaults: View Options' Use as Defaults)
 *   [View]      PathBar=false StatusBar=false (View > Show Path Bar, Show Status Bar)
 *   [Desktop]   what shows on it, and its own icon size, spacing and labels (desktop.c)
 */
#include "files.h"
#include <glib/gstdio.h>
#include <string.h>

Prefs prefs;

static const struct {
	const char *key;
	guint32 bit;
} side_keys[] = {
	{"Recents", SIDE_RECENTS}, {"Applications", SIDE_APPS}, {"Desktop", SIDE_DESKTOP}, {"Documents", SIDE_DOCUMENTS},
	{"Downloads", SIDE_DOWNLOADS}, {"Home", SIDE_HOME}, {"Music", SIDE_MUSIC}, {"Pictures", SIDE_PICTURES},
	{"Videos", SIDE_VIDEOS}, {"HardDisks", SIDE_HD}, {"ExternalDisks", SIDE_EXTERNAL}, {"Discs", SIDE_DISCS},
	{"Servers", SIDE_SERVERS}, {"Trash", SIDE_TRASH}, {"Tags", SIDE_TAGS},
};

static char *conf_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "files.conf", NULL);
}

static gboolean get_bool(GKeyFile *k, const char *g, const char *key, gboolean def)
{
	GError *e = NULL;
	gboolean v = g_key_file_get_boolean(k, g, key, &e);
	if (e) {
		g_error_free(e);
		return def;
	}
	return v;
}

static int get_int(GKeyFile *k, const char *g, const char *key, int def, int lo, int hi)
{
	GError *e = NULL;
	int v = g_key_file_get_integer(k, g, key, &e);
	if (e) {
		g_error_free(e);
		return def;
	}
	return CLAMP(v, lo, hi);
}

static guint8 get_tags(GKeyFile *k, const char *key)
{
	char **names = g_key_file_get_string_list(k, "Tags", key, NULL, NULL);
	if (!names)
		return 0x7f;          /* all seven, at first */
	guint8 m = 0;
	for (char **n = names; *n; n++) {
		int t = tag_index(*n);
		if (t >= 0)
			m |= 1 << t;
	}
	g_strfreev(names);
	return m;
}

static void set_tags(GKeyFile *k, const char *key, guint8 m)
{
	const char *names[N_TAGS];
	gsize n = 0;
	for (int t = 0; t < N_TAGS; t++)
		if (m & (1 << t))
			names[n++] = tag_names[t];
	g_key_file_set_string_list(k, "Tags", key, names, n);
}

void prefs_load(void)
{
	char *path = conf_path();
	GKeyFile *k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL);
	g_free(prefs.new_window);
	prefs.new_window = g_key_file_get_string(k, "General", "NewWindow", NULL);
	if (!prefs.new_window)
		prefs.new_window = g_strdup("home");
	prefs.tabs = get_bool(k, "General", "FoldersInTabs", TRUE);
	prefs.tags_side = get_tags(k, "Sidebar");
	prefs.tags_menu = get_tags(k, "Menu");
	prefs.side = 0;
	for (guint i = 0; i < G_N_ELEMENTS(side_keys); i++)
		if (get_bool(k, "Sidebar", side_keys[i].key, TRUE))
			prefs.side |= side_keys[i].bit;
	prefs.show_ext = get_bool(k, "Advanced", "ShowExtensions", TRUE);
	prefs.warn_ext = get_bool(k, "Advanced", "WarnExtension", TRUE);
	prefs.warn_trash = get_bool(k, "Advanced", "WarnEmptyTrash", TRUE);
	prefs.purge_trash = get_bool(k, "Advanced", "EmptyTrashAfter30Days", FALSE);
	prefs.folders_top = get_bool(k, "Advanced", "FoldersOnTop", FALSE);
	prefs.folders_top_desk = get_bool(k, "Advanced", "FoldersOnTopDesktop", FALSE);
	prefs.icon_size = get_int(k, "Icons", "IconSize", 64, 16, 128);
	prefs.spacing = get_int(k, "Icons", "GridSpacing", 0, 0, 60);
	prefs.text_px = get_int(k, "Icons", "TextSize", 12, 10, 16);
	char *lp = g_key_file_get_string(k, "Icons", "LabelPosition", NULL);
	prefs.label_right = !g_strcmp0(lp, "right");
	g_free(lp);
	prefs.previews = get_bool(k, "Icons", "IconPreview", TRUE);
	prefs.path_bar = get_bool(k, "View", "PathBar", FALSE);
	prefs.status_bar = get_bool(k, "View", "StatusBar", FALSE);
	g_key_file_free(k);
	g_free(path);
}

void prefs_save(void)
{
	char *path = conf_path(), *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	GKeyFile *k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_KEEP_COMMENTS, NULL);   /* [Desktop] and the rest stay */
	g_key_file_set_string(k, "General", "NewWindow", prefs.new_window);
	g_key_file_set_boolean(k, "General", "FoldersInTabs", prefs.tabs);
	set_tags(k, "Sidebar", prefs.tags_side);
	set_tags(k, "Menu", prefs.tags_menu);
	for (guint i = 0; i < G_N_ELEMENTS(side_keys); i++)
		g_key_file_set_boolean(k, "Sidebar", side_keys[i].key, (prefs.side & side_keys[i].bit) != 0);
	g_key_file_set_boolean(k, "Advanced", "ShowExtensions", prefs.show_ext);
	g_key_file_set_boolean(k, "Advanced", "WarnExtension", prefs.warn_ext);
	g_key_file_set_boolean(k, "Advanced", "WarnEmptyTrash", prefs.warn_trash);
	g_key_file_set_boolean(k, "Advanced", "EmptyTrashAfter30Days", prefs.purge_trash);
	g_key_file_set_boolean(k, "Advanced", "FoldersOnTop", prefs.folders_top);
	g_key_file_set_boolean(k, "Advanced", "FoldersOnTopDesktop", prefs.folders_top_desk);
	g_key_file_set_integer(k, "Icons", "IconSize", prefs.icon_size);
	g_key_file_set_integer(k, "Icons", "GridSpacing", prefs.spacing);
	g_key_file_set_integer(k, "Icons", "TextSize", prefs.text_px);
	g_key_file_set_string(k, "Icons", "LabelPosition", prefs.label_right ? "right" : "bottom");
	g_key_file_set_boolean(k, "Icons", "IconPreview", prefs.previews);
	g_key_file_set_boolean(k, "View", "PathBar", prefs.path_bar);
	g_key_file_set_boolean(k, "View", "StatusBar", prefs.status_bar);
	g_key_file_save_to_file(k, path, NULL);
	g_key_file_free(k);
	g_free(dir);
	g_free(path);
}

/* The desktop's part of files.conf, [Desktop]: which disks show (General). */
static gboolean desk_get(const char *key, gboolean def)
{
	char *path = conf_path();
	GKeyFile *k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL);
	gboolean v = get_bool(k, "Desktop", key, def);
	g_key_file_free(k);
	g_free(path);
	return v;
}

static void desk_set(const char *key, gboolean v)
{
	char *path = conf_path(), *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	GKeyFile *k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_boolean(k, "Desktop", key, v);
	g_key_file_save_to_file(k, path, NULL);
	g_key_file_free(k);
	g_free(dir);
	g_free(path);
}

/* ---- Names, with or without their extensions (Show all filename extensions) ---- */

/* How much of an item's name to show: all of it, or without an extension that says
 * what kind of file it is (a known kind; never a folder's or a program's, or a name
 * that is only an extension). */
int entry_label_len(Entry *e)
{
	int n = (int)strlen(e->name);
	if (prefs.show_ext || e->is_dir || e->is_app || e->dummy || e->header)
		return n;
	const char *dot = strrchr(e->name, '.');
	if (!dot || dot == e->name || !dot[1] || strlen(dot) > 8 || strchr(dot, ' '))
		return n;
	if (!e->type || !strcmp(e->type, "application/octet-stream"))
		return n;
	return (int)(dot - e->name);
}

char *entry_label(Entry *e)
{
	return g_strndup(e->name, entry_label_len(e));
}

/* A rename's new name, when extensions are hidden and none was typed: the old one
 * kept, as the Mac does. NULL: as typed. */
static char *keep_hidden_ext(GFile *file, const char *new_name)
{
	if (prefs.show_ext || strchr(new_name + 1, '.'))
		return NULL;
	char *old = g_file_get_basename(file);
	const char *dot = old ? strrchr(old, '.') : NULL;
	char *r = NULL;
	if (dot && dot != old && dot[1] && strlen(dot) <= 8 && !strchr(dot, ' ')) {
		char *type = g_content_type_guess(old, NULL, 0, NULL);
		if (type && strcmp(type, "application/octet-stream"))
			r = g_strconcat(new_name, dot, NULL);
		g_free(type);
	}
	g_free(old);
	return r;
}

static const char *ext_of(const char *name)
{
	const char *dot = strrchr(name, '.');
	return dot && dot != name && dot[1] ? dot : NULL;
}

/* The name a rename ends with, after "Show warning before changing an extension"
 * (NULL: not renamed). */
char *prefs_rename_name(GtkWindow *parent, GFile *file, const char *typed)
{
	char *kept = keep_hidden_ext(file, typed);
	char *name = kept ? kept : g_strdup(typed);
	if (!prefs.warn_ext)
		return name;
	char *old = g_file_get_basename(file);
	GFileType ft = g_file_query_file_type(file, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL);
	const char *oe = ext_of(old), *ne = ext_of(name);
	if (ft == G_FILE_TYPE_DIRECTORY || !g_strcmp0(oe, ne) || (oe && ne && !g_ascii_strcasecmp(oe, ne)) || (!oe && !ne)) {
		g_free(old);
		return name;
	}
	GtkWidget *d;
	char *keep, *use;
	if (oe && ne) {
		d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
					   "Are you sure you want to change the extension from “%s” to “%s”?", oe, ne);
		keep = g_strdup_printf("Keep %s", oe);
		use = g_strdup_printf("Use %s", ne);
	} else if (oe) {
		d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
					   "Are you sure you want to remove the extension “%s”?", oe);
		keep = g_strdup("Keep");
		use = g_strdup("Remove");
	} else {
		d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
					   "Are you sure you want to add the extension “%s” to the end of the name?", ne);
		keep = g_strdup("Don’t Add");
		use = g_strdup("Add");
	}
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
						 "If you make this change, your document may open in a different program.");
	gtk_dialog_add_button(GTK_DIALOG(d), keep, GTK_RESPONSE_REJECT);
	gtk_dialog_add_button(GTK_DIALOG(d), use, GTK_RESPONSE_ACCEPT);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_REJECT);
	gtk_window_set_title(GTK_WINDOW(d), "");
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	if (r == GTK_RESPONSE_REJECT) {
		/* Keep the old extension: the new name's stem with it (or none at all). */
		char *stem = ne ? g_strndup(name, ne - name) : g_strdup(name);
		g_free(name);
		name = oe ? g_strconcat(stem, oe, NULL) : g_strdup(stem);
		g_free(stem);
	} else if (r != GTK_RESPONSE_ACCEPT) {
		g_clear_pointer(&name, g_free);
	}
	g_free(keep);
	g_free(use);
	g_free(old);
	return name;
}

/* ---- New windows (General) ---- */

GFile *prefs_new_window_location(void)
{
	const char *n = prefs.new_window;
	const char *dir = NULL;
	if (!g_strcmp0(n, "recents"))
		return virtual_place(-1);
	if (!g_strcmp0(n, "computer"))
		return g_file_new_for_path("/");
	if (!g_strcmp0(n, "desktop"))
		dir = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
	else if (!g_strcmp0(n, "documents"))
		dir = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
	else if (!g_strcmp0(n, "downloads"))
		dir = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
	else if (n && n[0] == '/' && g_file_test(n, G_FILE_TEST_IS_DIR))
		dir = n;
	return g_file_new_for_path(dir && g_file_test(dir, G_FILE_TEST_IS_DIR) ? dir : g_get_home_dir());
}

/* ---- The Trash: items there more than 30 days, erased (Advanced) ---- */

/* The Trash in your home folder (~/.local/share/Trash, as freedesktop.org's Trash
 * specification has it): each item's .trashinfo says when it was put there. Read
 * directly, so it works with or without gvfs. */
static void purge_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	(void)data;
	(void)c;
	char *root = g_build_filename(g_get_user_data_dir(), "Trash", NULL), *info = g_build_filename(root, "info", NULL);
	GDir *dir = g_dir_open(info, 0, NULL);
	GDateTime *now = g_date_time_new_now_local();
	int gone = 0;
	const char *n;
	while (dir && (n = g_dir_read_name(dir))) {
		if (!g_str_has_suffix(n, ".trashinfo"))
			continue;
		char *ip = g_build_filename(info, n, NULL);
		GKeyFile *k = g_key_file_new();
		char *when = g_key_file_load_from_file(k, ip, G_KEY_FILE_NONE, NULL) ? g_key_file_get_string(k, "Trash Info", "DeletionDate", NULL) : NULL;
		GTimeZone *tz = g_time_zone_new_local();
		GDateTime *d = when ? g_date_time_new_from_iso8601(when, tz) : NULL;
		g_time_zone_unref(tz);
		if (d && g_date_time_difference(now, d) > (GTimeSpan)30 * G_TIME_SPAN_DAY) {
			char *name = g_strndup(n, strlen(n) - strlen(".trashinfo"));
			char *fp = g_build_filename(root, "files", name, NULL);
			const char *argv[] = {"rm", "-rf", "--", fp, NULL};   /* (a folder and all in it) */
			int st = 1;
			if (g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL, &st, NULL) &&
			    st == 0 && !g_file_test(fp, G_FILE_TEST_EXISTS)) {
				g_unlink(ip);
				gone++;
			}
			g_free(fp);
			g_free(name);
		}
		if (d)
			g_date_time_unref(d);
		g_free(when);
		g_key_file_free(k);
		g_free(ip);
	}
	if (dir)
		g_dir_close(dir);
	g_date_time_unref(now);
	g_free(info);
	g_free(root);
	g_task_return_int(t, gone);
}

/* Run when Files starts for the session, and when the setting is turned on. */
void prefs_purge_trash(void)
{
	if (!prefs.purge_trash)
		return;
	GTask *t = g_task_new(NULL, NULL, NULL, NULL);
	g_task_run_in_thread(t, purge_thread);
	g_object_unref(t);
}

/* ---- The window ---- */

static GtkWidget *pwin, *pstack, *ptab[4];
static const char *const TABS[] = {"General", "Tags", "Sidebar", "Advanced"};

/* What a change touches, taken up at once by every window and the desktop. */
enum { CH_SIDEBAR = 1, CH_VIEWS = 2, CH_SORT = 4, CH_DESKTOP = 8 };

static void changed(int what)
{
	prefs_save();
	win_prefs_changed((what & CH_SIDEBAR) != 0, (what & (CH_VIEWS | CH_SORT)) != 0);
	if (what & (CH_DESKTOP | CH_VIEWS | CH_SORT))
		desk_prefs_changed();
}

typedef struct {
	gboolean *flag;
	guint32 *bits;
	guint8 *bits8;
	guint32 bit;
	int what;
} Bind;

static void on_check(GtkToggleButton *b, Bind *bd)
{
	gboolean on = gtk_toggle_button_get_active(b);
	if (bd->flag)
		*bd->flag = on;
	else if (bd->bits)
		*bd->bits = on ? *bd->bits | bd->bit : *bd->bits & ~bd->bit;
	else if (bd->bits8)
		*bd->bits8 = (guint8)(on ? *bd->bits8 | bd->bit : *bd->bits8 & ~bd->bit);
	changed(bd->what);
	if (bd->flag == &prefs.purge_trash && on)
		prefs_purge_trash();
}

static GtkWidget *check(const char *label, gboolean *flag, guint32 *bits, guint8 *bits8, guint32 bit, int what)
{
	GtkWidget *c = gtk_check_button_new_with_label(label);
	gboolean on = flag ? *flag : bits ? (*bits & bit) != 0 : (*bits8 & bit) != 0;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(c), on);
	Bind *bd = g_new0(Bind, 1);
	bd->flag = flag;
	bd->bits = bits;
	bd->bits8 = bits8;
	bd->bit = bit;
	bd->what = what;
	g_signal_connect_data(c, "toggled", G_CALLBACK(on_check), bd, (GClosureNotify)(void (*)(void))g_free, 0);
	return c;
}

static void on_desk_check(GtkToggleButton *b, gpointer key)
{
	desk_set(key, gtk_toggle_button_get_active(b));
	desk_prefs_changed();
}

static GtkWidget *desk_check(const char *label, const char *key, gboolean def)
{
	GtkWidget *c = gtk_check_button_new_with_label(label);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(c), desk_get(key, def));
	g_signal_connect(c, "toggled", G_CALLBACK(on_desk_check), (gpointer)key);
	return c;
}

static GtkWidget *heading(const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	add_class(l, "pref-heading");
	return l;
}

static GtkWidget *page_box(void)
{
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_set_margin_start(b, 28);
	gtk_widget_set_margin_end(b, 28);
	gtk_widget_set_margin_top(b, 18);
	gtk_widget_set_margin_bottom(b, 20);
	return b;
}

static GtkWidget *indent(GtkWidget *w)
{
	gtk_widget_set_margin_start(w, 18);
	return w;
}

/* New Finder windows show: the places, then Other… for any folder. */
static const char *const nw_keys[] = {"recents", "computer", "home", "desktop", "documents", "downloads"};

static void on_new_window(GtkComboBox *c, gpointer u)
{
	(void)u;
	const char *id = gtk_combo_box_get_active_id(c);
	if (!id)
		return;
	if (!strcmp(id, "other")) {
		GtkWidget *fc = gtk_file_chooser_dialog_new("Choose a Folder", GTK_WINDOW(pwin), GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "Cancel",
							    GTK_RESPONSE_CANCEL, "Choose", GTK_RESPONSE_ACCEPT, NULL);
		if (gtk_dialog_run(GTK_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
			g_free(prefs.new_window);
			prefs.new_window = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
			char *base = g_path_get_basename(prefs.new_window);
			gtk_combo_box_text_insert(GTK_COMBO_BOX_TEXT(c), 6, prefs.new_window, base);
			g_free(base);
			changed(0);
		}
		gtk_widget_destroy(fc);
		gtk_combo_box_set_active_id(c, prefs.new_window);
		return;
	}
	g_free(prefs.new_window);
	prefs.new_window = g_strdup(id);
	changed(0);
}

static GtkWidget *page_general(void)
{
	GtkWidget *b = page_box();
	gtk_box_pack_start(GTK_BOX(b), heading("Show these items on the desktop:"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), indent(desk_check("Hard disks", "HardDisks", FALSE)), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), indent(desk_check("External disks", "ExternalDisks", TRUE)), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), indent(desk_check("CDs, DVDs and iPods", "Discs", TRUE)), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), indent(desk_check("Connected servers", "Servers", TRUE)), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), heading("New Files windows show:"), FALSE, FALSE, 8);
	GtkWidget *c = gtk_combo_box_text_new();
	char *hd = disk_root_name();
	const char *names[] = {"Recents", hd, g_get_user_name(), "Desktop", "Documents", "Downloads"};
	for (int i = 0; i < 6; i++)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), nw_keys[i], names[i]);
	if (prefs.new_window && prefs.new_window[0] == '/') {
		char *base = g_path_get_basename(prefs.new_window);
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), prefs.new_window, base);
		g_free(base);
	}
	gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), "other", "Other…");
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), prefs.new_window);
	g_free(hd);
	g_signal_connect(c, "changed", G_CALLBACK(on_new_window), NULL);
	gtk_widget_set_halign(c, GTK_ALIGN_START);
	gtk_widget_set_size_request(c, 220, -1);
	gtk_box_pack_start(GTK_BOX(b), indent(c), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), check("Open folders in tabs instead of new windows", &prefs.tabs, NULL, NULL, 0, 0), FALSE, FALSE, 10);
	GtkWidget *n = gtk_label_new("(Command-double-click a folder, or click it with the middle button.)");
	gtk_label_set_xalign(GTK_LABEL(n), 0);
	add_class(n, "pref-note");
	gtk_box_pack_start(GTK_BOX(b), indent(n), FALSE, FALSE, 0);
	return b;
}

/* Tags: each colour, shown in the sidebar, and in the menus' row of colours. */
static gboolean draw_dot(GtkWidget *w, cairo_t *cr, gpointer p)
{
	int t = GPOINTER_TO_INT(p);
	int h = gtk_widget_get_allocated_height(w);
	tags_draw_dots(cr, (guint8)(1 << t), 4, h / 2.0, 6, tag_colours[t]);
	return TRUE;
}

static GtkWidget *page_tags(void)
{
	GtkWidget *b = page_box();
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 6);
	gtk_grid_set_column_spacing(GTK_GRID(g), 18);
	GtkWidget *h1 = heading("Tag"), *h2 = heading("In the sidebar"), *h3 = heading("In menus");
	gtk_grid_attach(GTK_GRID(g), h1, 0, 0, 2, 1);
	gtk_grid_attach(GTK_GRID(g), h2, 2, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), h3, 3, 0, 1, 1);
	for (int t = 0; t < N_TAGS; t++) {
		GtkWidget *dot = gtk_drawing_area_new();
		gtk_widget_set_size_request(dot, 18, 18);
		g_signal_connect(dot, "draw", G_CALLBACK(draw_dot), GINT_TO_POINTER(t));
		GtkWidget *name = gtk_label_new(tag_names[t]);
		gtk_label_set_xalign(GTK_LABEL(name), 0);
		GtkWidget *s = check("", NULL, NULL, &prefs.tags_side, 1u << t, CH_SIDEBAR), *m = check("", NULL, NULL, &prefs.tags_menu, 1u << t, 0);
		gtk_widget_set_halign(s, GTK_ALIGN_CENTER);
		gtk_widget_set_halign(m, GTK_ALIGN_CENTER);
		gtk_grid_attach(GTK_GRID(g), dot, 0, t + 1, 1, 1);
		gtk_grid_attach(GTK_GRID(g), name, 1, t + 1, 1, 1);
		gtk_grid_attach(GTK_GRID(g), s, 2, t + 1, 1, 1);
		gtk_grid_attach(GTK_GRID(g), m, 3, t + 1, 1, 1);
	}
	gtk_box_pack_start(GTK_BOX(b), g, FALSE, FALSE, 0);
	GtkWidget *n = gtk_label_new("The colours ticked “In menus” are the ones in an item’s context menu.");
	gtk_label_set_xalign(GTK_LABEL(n), 0);
	gtk_label_set_line_wrap(GTK_LABEL(n), TRUE);
	add_class(n, "pref-note");
	gtk_box_pack_start(GTK_BOX(b), n, FALSE, FALSE, 12);
	return b;
}

static GtkWidget *page_sidebar(void)
{
	/* Two columns, so it fits a 12-inch screen: Favourites; Locations and Tags. */
	GtkWidget *b = page_box();
	gtk_box_pack_start(GTK_BOX(b), heading("Show these items in the sidebar:"), FALSE, FALSE, 0);
	GtkWidget *cols = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 28), *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6),
		  *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_box_pack_start(GTK_BOX(cols), left, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(cols), right, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), cols, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(left), heading("Favourites"), FALSE, FALSE, 0);
	static const char *fav[] = {"Recents", "Applications", "Desktop", "Documents", "Downloads", NULL, "Music", "Pictures", "Videos"};
	static const guint32 favb[] = {SIDE_RECENTS, SIDE_APPS, SIDE_DESKTOP, SIDE_DOCUMENTS, SIDE_DOWNLOADS, SIDE_HOME, SIDE_MUSIC, SIDE_PICTURES, SIDE_VIDEOS};
	for (guint i = 0; i < G_N_ELEMENTS(favb); i++)
		gtk_box_pack_start(GTK_BOX(left), indent(check(fav[i] ? fav[i] : g_get_user_name(), NULL, &prefs.side, NULL, favb[i], CH_SIDEBAR)),
				   FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(right), heading("Locations"), FALSE, FALSE, 0);
	char *hd = disk_root_name();
	const char *loc[] = {hd, "External disks", "CDs, DVDs and iPods", "Connected servers", "Trash"};
	const guint32 locb[] = {SIDE_HD, SIDE_EXTERNAL, SIDE_DISCS, SIDE_SERVERS, SIDE_TRASH};
	for (guint i = 0; i < G_N_ELEMENTS(locb); i++)
		gtk_box_pack_start(GTK_BOX(right), indent(check(loc[i], NULL, &prefs.side, NULL, locb[i], CH_SIDEBAR)), FALSE, FALSE, 0);
	g_free(hd);
	gtk_box_pack_start(GTK_BOX(right), heading("Tags"), FALSE, FALSE, 6);
	gtk_box_pack_start(GTK_BOX(right), indent(check("Tags (the colours: see Tags)", NULL, &prefs.side, NULL, SIDE_TAGS, CH_SIDEBAR)), FALSE, FALSE, 0);
	return b;
}

static GtkWidget *page_advanced(void)
{
	GtkWidget *b = page_box();
	gtk_box_pack_start(GTK_BOX(b), check("Show all filename extensions", &prefs.show_ext, NULL, NULL, 0, CH_VIEWS), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), check("Show warning before changing an extension", &prefs.warn_ext, NULL, NULL, 0, 0), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), check("Show warning before emptying the Trash", &prefs.warn_trash, NULL, NULL, 0, 0), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), check("Remove items from the Trash after 30 days", &prefs.purge_trash, NULL, NULL, 0, 0), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), heading("Keep folders on top:"), FALSE, FALSE, 8);
	gtk_box_pack_start(GTK_BOX(b), indent(check("In windows when sorting by name", &prefs.folders_top, NULL, NULL, 0, CH_SORT)), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), indent(check("On Desktop", &prefs.folders_top_desk, NULL, NULL, 0, CH_DESKTOP)), FALSE, FALSE, 0);
	return b;
}

static void on_tab(GtkToggleButton *b, gpointer u)
{
	int i = GPOINTER_TO_INT(u);
	if (!gtk_toggle_button_get_active(b)) {
		gboolean any = FALSE;
		for (int k = 0; k < 4; k++)
			any |= gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ptab[k]));
		if (!any)
			gtk_toggle_button_set_active(b, TRUE);
		return;
	}
	for (int k = 0; k < 4; k++)
		if (k != i)
			gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ptab[k]), FALSE);
	gtk_stack_set_visible_child_name(GTK_STACK(pstack), TABS[i]);
	gtk_window_set_title(GTK_WINDOW(pwin), TABS[i]);
}

static gboolean on_prefs_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)u;
	gboolean cmd = (e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)) != 0;
	if (e->keyval == GDK_KEY_Escape || (cmd && (e->keyval == GDK_KEY_w || e->keyval == GDK_KEY_comma))) {
		gtk_widget_destroy(w);
		return TRUE;
	}
	return FALSE;
}

static GtkWidget *tab_icon(int i)
{
	static const char *glyphs[] = {"prefs-general", "tag", "sidebar", "gear"};
	return glyph_new(glyphs[i], 32);
}

void prefs_show(GtkWindow *parent, int page)
{
	page = CLAMP(page, 0, 3);
	if (pwin) {
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ptab[page]), TRUE);
		gtk_window_present(GTK_WINDOW(pwin));
		return;
	}
	pwin = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	add_class(pwin, "g4-files-aux");
	add_class(pwin, "prefs");
	gtk_window_set_resizable(GTK_WINDOW(pwin), FALSE);
	if (parent)
		gtk_window_set_transient_for(GTK_WINDOW(pwin), parent);
	gtk_window_set_position(GTK_WINDOW(pwin), GTK_WIN_POS_CENTER);
	g_signal_connect(pwin, "destroy", G_CALLBACK(gtk_widget_destroyed), &pwin);
	g_signal_connect(pwin, "key-press-event", G_CALLBACK(on_prefs_key), NULL);
	GtkWidget *vb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(pwin), vb);
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	add_class(bar, "prefbar");
	gtk_widget_set_halign(bar, GTK_ALIGN_CENTER);
	GtkWidget *bar_bg = gtk_event_box_new();
	add_class(bar_bg, "prefbar-bg");
	gtk_container_add(GTK_CONTAINER(bar_bg), bar);
	gtk_box_pack_start(GTK_BOX(vb), bar_bg, FALSE, FALSE, 0);
	pstack = gtk_stack_new();
	gtk_stack_set_vhomogeneous(GTK_STACK(pstack), FALSE);
	gtk_stack_set_hhomogeneous(GTK_STACK(pstack), TRUE);
	gtk_stack_add_named(GTK_STACK(pstack), page_general(), TABS[0]);
	gtk_stack_add_named(GTK_STACK(pstack), page_tags(), TABS[1]);
	gtk_stack_add_named(GTK_STACK(pstack), page_sidebar(), TABS[2]);
	gtk_stack_add_named(GTK_STACK(pstack), page_advanced(), TABS[3]);
	gtk_box_pack_start(GTK_BOX(vb), pstack, TRUE, TRUE, 0);
	for (int i = 0; i < 4; i++) {
		ptab[i] = gtk_toggle_button_new();
		GtkWidget *bx = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		gtk_box_pack_start(GTK_BOX(bx), tab_icon(i), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(bx), gtk_label_new(TABS[i]), FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(ptab[i]), bx);
		gtk_widget_set_can_focus(ptab[i], FALSE);
		g_signal_connect(ptab[i], "toggled", G_CALLBACK(on_tab), GINT_TO_POINTER(i));
		gtk_box_pack_start(GTK_BOX(bar), ptab[i], FALSE, FALSE, 0);
	}
	gtk_widget_show_all(pwin);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ptab[page]), TRUE);
	gtk_window_set_title(GTK_WINDOW(pwin), TABS[page]);
	gtk_window_present(GTK_WINDOW(pwin));
}

/* ======================================================================== */
/* View Options (Command-J): the Icons view's look, for a window or the desktop */
/* ======================================================================== */

typedef struct {
	Win *w;
	GtkWidget *win, *size, *size_label, *spacing, *text, *bottom, *right, *preview, *sort, *icons_box, *note, *defaults;
	gboolean filling;
} VO;

static VO *vo;

static void vo_read(VO *v, ViewLook *l, int *sort)
{
	if (v->w->desk)
		desk_get_look(v->w->desk, l, sort);
	else
		win_get_look(v->w, l, sort);
}

static void vo_apply(VO *v)
{
	if (v->filling)
		return;
	ViewLook l;
	l.icon = ((int)gtk_range_get_value(GTK_RANGE(v->size)) + 2) / 4 * 4;   /* (in fours, as the Mac's) */
	l.spacing = (int)gtk_range_get_value(GTK_RANGE(v->spacing));
	l.text_px = 10 + gtk_combo_box_get_active(GTK_COMBO_BOX(v->text));
	l.label_right = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(v->right));
	l.previews = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(v->preview));
	char t[32];
	snprintf(t, sizeof t, "%d × %d", l.icon, l.icon);
	gtk_label_set_text(GTK_LABEL(v->size_label), t);
	if (v->w->desk)
		desk_set_look(v->w->desk, &l);
	else
		win_set_look(v->w, &l);
}

static void on_vo_changed(GtkWidget *wd, VO *v)
{
	(void)wd;
	vo_apply(v);
}

static void on_vo_sort(GtkComboBox *c, VO *v)
{
	if (v->filling)
		return;
	const char *id = gtk_combo_box_get_active_id(c);
	if (!id)
		return;
	if (v->w->desk) {
		char a[32];
		snprintf(a, sizeof a, "sort-%s", id);
		desk_action(v->w->desk, a);
	} else
		win_set_sort(v->w, atoi(id));
}

static void on_vo_defaults(GtkButton *b, VO *v)
{
	(void)b;
	ViewLook l;
	int sort;
	vo_read(v, &l, &sort);
	prefs.icon_size = l.icon;
	prefs.spacing = l.spacing;
	prefs.text_px = l.text_px;
	prefs.label_right = l.label_right;
	prefs.previews = l.previews;
	prefs_save();
}

static void vo_fill(VO *v)
{
	v->filling = TRUE;
	ViewLook l;
	int sort;
	vo_read(v, &l, &sort);
	gboolean desk = v->w->desk != NULL, icons = desk || v->w->mode == VIEW_ICONS;
	char *title = desk ? g_strdup("Desktop") : g_strdup(v->w->title ? v->w->title : "Files");
	gtk_window_set_title(GTK_WINDOW(v->win), title);
	g_free(title);
	gtk_range_set_value(GTK_RANGE(v->size), l.icon);
	gtk_range_set_value(GTK_RANGE(v->spacing), l.spacing);
	gtk_combo_box_set_active(GTK_COMBO_BOX(v->text), CLAMP(l.text_px, 10, 16) - 10);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(l.label_right ? v->right : v->bottom), TRUE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(v->preview), l.previews);
	char t[32];
	snprintf(t, sizeof t, "%d × %d", l.icon, l.icon);
	gtk_label_set_text(GTK_LABEL(v->size_label), t);
	/* Sort By: the desktop's (None, Snap to Grid, then by a key) or a window's. */
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(v->sort));
	if (desk) {
		const char *ids[] = {"none", "grid", "name", "kind", "date", "size", "tags"};
		const char *names[] = {"None", "Snap to Grid", "Name", "Kind", "Date Modified", "Size", "Tags"};
		for (int i = 0; i < 7; i++)
			gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(v->sort), ids[i], names[i]);
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(v->sort), desk_sort_by(v->w->desk));
	} else {
		const char *names[] = {"Name", "Date Modified", "Size", "Kind"};
		for (int i = 0; i < 4; i++) {
			char id[4];
			snprintf(id, sizeof id, "%d", i);
			gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(v->sort), id, names[i]);
		}
		gtk_combo_box_set_active(GTK_COMBO_BOX(v->sort), CLAMP(sort, 0, 3));
	}
	gtk_widget_set_visible(v->icons_box, icons);
	gtk_widget_set_visible(v->note, !icons);
	gtk_widget_set_visible(v->defaults, !desk && icons);
	v->filling = FALSE;
}

static void on_vo_destroy(GtkWidget *wd, gpointer u)
{
	(void)wd;
	(void)u;
	g_free(vo);
	vo = NULL;
}

static GtkWidget *vo_row(GtkWidget *box, const char *label)
{
	GtkWidget *l = gtk_label_new(label);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	add_class(l, "vo-caption");
	gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
	return l;
}

/* The window (or desktop) View Options shows: it follows Command-J, and goes when it does. */
void view_options_forget(Win *w)
{
	if (vo && vo->w == w)
		gtk_widget_destroy(vo->win);
}

void view_options_show(Win *w)
{
	if (vo) {
		if (vo->w == w) {
			gtk_widget_destroy(vo->win);     /* Command-J again: hidden, as the Mac's */
			return;
		}
		vo->w = w;
		vo_fill(vo);
		gtk_window_present(GTK_WINDOW(vo->win));
		return;
	}
	vo = g_new0(VO, 1);
	vo->w = w;
	VO *v = vo;
	v->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	add_class(v->win, "g4-files-aux");
	add_class(v->win, "view-options");
	gtk_window_set_type_hint(GTK_WINDOW(v->win), GDK_WINDOW_TYPE_HINT_UTILITY);
	gtk_window_set_resizable(GTK_WINDOW(v->win), FALSE);
	gtk_window_set_transient_for(GTK_WINDOW(v->win), GTK_WINDOW(w->window));
	g_signal_connect(v->win, "destroy", G_CALLBACK(on_vo_destroy), NULL);
	g_signal_connect(v->win, "key-press-event", G_CALLBACK(on_prefs_key), NULL);
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_set_margin_start(b, 16);
	gtk_widget_set_margin_end(b, 16);
	gtk_widget_set_margin_top(b, 12);
	gtk_widget_set_margin_bottom(b, 14);
	gtk_container_add(GTK_CONTAINER(v->win), b);
	GtkWidget *sr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *sl = gtk_label_new("Sort By:");
	add_class(sl, "vo-caption");
	gtk_box_pack_start(GTK_BOX(sr), sl, FALSE, FALSE, 0);
	v->sort = gtk_combo_box_text_new();
	gtk_box_pack_start(GTK_BOX(sr), v->sort, TRUE, TRUE, 0);
	g_signal_connect(v->sort, "changed", G_CALLBACK(on_vo_sort), v);
	gtk_box_pack_start(GTK_BOX(b), sr, FALSE, FALSE, 0);

	v->icons_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_box_pack_start(GTK_BOX(b), v->icons_box, FALSE, FALSE, 0);
	GtkWidget *ib = v->icons_box;
	gtk_box_pack_start(GTK_BOX(ib), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 4);
	GtkWidget *sz = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	vo_row(sz, "Icon size:");
	v->size_label = gtk_label_new("");
	add_class(v->size_label, "vo-value");
	gtk_box_pack_end(GTK_BOX(sz), v->size_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ib), sz, FALSE, FALSE, 0);
	GtkWidget *s1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_box_pack_start(GTK_BOX(s1), glyph_new("icons", 10), FALSE, FALSE, 0);
	v->size = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 16, 128, 4);
	gtk_scale_set_draw_value(GTK_SCALE(v->size), FALSE);
	gtk_widget_set_size_request(v->size, 180, -1);
	gtk_box_pack_start(GTK_BOX(s1), v->size, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(s1), glyph_new("icons", 18), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ib), s1, FALSE, FALSE, 0);
	vo_row(ib, "Grid spacing:");
	GtkWidget *s2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_box_pack_start(GTK_BOX(s2), glyph_new("grid-tight", 14), FALSE, FALSE, 0);
	v->spacing = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 60, 4);
	gtk_scale_set_draw_value(GTK_SCALE(v->spacing), FALSE);
	gtk_box_pack_start(GTK_BOX(s2), v->spacing, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(s2), glyph_new("grid-wide", 14), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ib), s2, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ib), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 4);
	GtkWidget *tr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	vo_row(tr, "Text size:");
	v->text = gtk_combo_box_text_new();
	for (int px = 10; px <= 16; px++) {
		char t[8];
		snprintf(t, sizeof t, "%d", px);
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(v->text), t);
	}
	gtk_box_pack_end(GTK_BOX(tr), v->text, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ib), tr, FALSE, FALSE, 0);
	GtkWidget *lr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	vo_row(lr, "Label position:");
	v->bottom = gtk_radio_button_new_with_label(NULL, "Bottom");
	v->right = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(v->bottom), "Right");
	gtk_box_pack_start(GTK_BOX(lr), v->bottom, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(lr), v->right, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ib), lr, FALSE, FALSE, 0);
	v->preview = gtk_check_button_new_with_label("Show icon preview");
	gtk_box_pack_start(GTK_BOX(ib), v->preview, FALSE, FALSE, 0);
	v->defaults = gtk_button_new_with_label("Use as Defaults");
	gtk_widget_set_halign(v->defaults, GTK_ALIGN_CENTER);
	g_signal_connect(v->defaults, "clicked", G_CALLBACK(on_vo_defaults), v);
	gtk_box_pack_start(GTK_BOX(ib), v->defaults, FALSE, FALSE, 8);
	v->note = gtk_label_new("Icon size, spacing and labels are the Icons view’s (Command-1).");
	add_class(v->note, "pref-note");
	gtk_label_set_line_wrap(GTK_LABEL(v->note), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(v->note), 30);
	gtk_box_pack_start(GTK_BOX(b), v->note, FALSE, FALSE, 4);
	g_signal_connect(v->size, "value-changed", G_CALLBACK(on_vo_changed), v);
	g_signal_connect(v->spacing, "value-changed", G_CALLBACK(on_vo_changed), v);
	g_signal_connect(v->text, "changed", G_CALLBACK(on_vo_changed), v);
	g_signal_connect(v->right, "toggled", G_CALLBACK(on_vo_changed), v);
	g_signal_connect(v->preview, "toggled", G_CALLBACK(on_vo_changed), v);
	gtk_widget_show_all(v->win);
	vo_fill(v);
	/* At the top right of the window it's for, as the Mac's. */
	int wx = 0, wy = 0, ww = 0, vw = 0, vh = 0;
	gtk_window_get_position(GTK_WINDOW(w->window), &wx, &wy);
	gtk_window_get_size(GTK_WINDOW(w->window), &ww, NULL);
	gtk_window_get_size(GTK_WINDOW(v->win), &vw, &vh);
	if (w->desk)          /* (the desktop's: at the left, clear of its icons) */
		gtk_window_move(GTK_WINDOW(v->win), 40, 60);
	else
		gtk_window_move(GTK_WINDOW(v->win), MAX(0, wx + ww - vw - 24), wy + 60);
	gtk_window_present(GTK_WINDOW(v->win));
}
