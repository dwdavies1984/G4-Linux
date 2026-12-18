/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4menu.h: a program's menus for the menu bar, from a table. g4-shell shows them, as the Mac's menu bar:
 * GTK exports a GtkApplication's menus over D-Bus (org.gtk.Menus), and g4-settingsd tells GTK the shell
 * shows them (the XSETTINGS Gtk/ShellShowsAppMenu and Gtk/ShellShowsMenubar). Under another desktop,
 * GtkApplicationWindow draws them in the window instead. The same file in each program that has it.
 *
 *   {"Text"}                                a menu; the first is the program's own, under its name
 *                                           (gtk_application_set_app_menu), the rest File, Edit... (menubar)
 *   {"New", "win.new", "<Primary>n"}        an item: its action and its key
 *   {"Basic", "app.mode::basic", "<Primary>1"}  a choice: the action's state, a string, says which is on
 *   {"-"}                                   a line between items
 *   {"+Open Recent", "recent"}              a submenu the program fills: g4_menu_part(app, "recent")
 *   {"=", "pin"}                            items the program fills, in line: g4_menu_part(app, "pin")
 *                                           (Pin Note or Unpin Note: a label that changes is a new item)
 *   {"{Decimal Places"} ... {"}"}           a submenu given here, its items until "}"
 *
 * A key is written with Control (<Primary>), as GTK shows it in a window's own menu bar elsewhere ("Ctrl+N"),
 * and set for its action with Command (Super) as well, as the programs' own keys have always been; g4-shell
 * shows it as the Mac does, "⌘N". Cut, Copy, Paste and Select All are only shown, not set, so a text field
 * keeps those keys; so is a key without Control (Delete, F5, a full stop), which typing would set off. A program that reads every key of its menus itself defines G4MENU_OWN_KEYS before this
 * file: its keys are then only shown (a key it leaves to a field, such as Command-Z in Find, stays the
 * field's), all but Hide's and Minimise's, which are this file's.
 * The program's own actions are kept: these are added only where it has none of its own:
 *   app.about (About NAME, first in the program's own menu unless the table has it: below),
 *   app.hide (every window minimised), app.quit (every window closed, as its close button would),
 *   app.minimise and app.zoom (the window in front), and app.cut, app.copy, app.paste and app.select-all
 *   (the field with the focus in the window in front).
 * A Window menu belongs only to a program with something of its own there (Calculator's paper tape): the
 * shell's own Window menu, with every window and desktop, shows for the rest. */
#ifndef G4MENU_H
#define G4MENU_H
#include <gtk/gtk.h>
#include <string.h>

typedef struct {
	const char *label, *action, *key;
} G4Menu;

static GtkWidget *g4_menu_focus(GtkApplication *app)
{
	GtkWindow *w = gtk_application_get_active_window(app);
	return w ? gtk_window_get_focus(w) : NULL;
}

static void g4_menu_edit(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)p;
	const char *name = g_action_get_name(G_ACTION(a));
	GtkWidget *f = g4_menu_focus(u);
	if (!f)
		return;
	if (GTK_IS_EDITABLE(f)) {
		GtkEditable *e = GTK_EDITABLE(f);
		if (!strcmp(name, "cut")) gtk_editable_cut_clipboard(e);
		else if (!strcmp(name, "copy")) gtk_editable_copy_clipboard(e);
		else if (!strcmp(name, "paste")) gtk_editable_paste_clipboard(e);
		else gtk_editable_select_region(e, 0, -1);
	} else if (GTK_IS_TEXT_VIEW(f) || GTK_IS_LABEL(f) || GTK_IS_TREE_VIEW(f)) {
		/* (each has these as signals: a label's and a tree's only where they apply) */
		const char *sig = !strcmp(name, "cut") ? "cut-clipboard" : !strcmp(name, "copy") ? "copy-clipboard"
				 : !strcmp(name, "paste") ? "paste-clipboard" : NULL;
		if (sig && g_signal_lookup(sig, G_OBJECT_TYPE(f)))
			g_signal_emit_by_name(f, sig);
		else if (!sig && GTK_IS_TEXT_VIEW(f))
			g_signal_emit_by_name(f, "select-all", TRUE);
		else if (!sig && GTK_IS_TREE_VIEW(f))
			gtk_tree_selection_select_all(gtk_tree_view_get_selection(GTK_TREE_VIEW(f)));
		else if (!sig && GTK_IS_LABEL(f))
			gtk_label_select_region(GTK_LABEL(f), 0, -1);
	}
}

/* ---- About NAME: the program's name and picture; its version, what it is and its licence, as its package
 * says (Portage's record of what's installed: the g4linux package whose files have this program); and the
 * release it's part of (/etc/os-release). A copy not installed from a package shows no version. ---- */

typedef struct {
	char *version, *licence, *what;
} G4MenuPackage;

static char *g4_menu_pkg_file(const char *dir, const char *name)
{
	g_autofree char *p = g_build_filename(dir, name, NULL);
	char *s = NULL;
	if (g_file_get_contents(p, &s, NULL, NULL))
		g_strstrip(s);
	return s;
}

static gboolean g4_menu_package(G4MenuPackage *pkg)
{
	static const char *const db = "/var/db/pkg/g4linux";
	g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
	GDir *d = exe ? g_dir_open(db, 0, NULL) : NULL;
	const char *pf;
	gboolean found = FALSE;
	g_autofree char *needle = exe ? g_strdup_printf("\nobj %s ", exe) : NULL;
	while (d && !found && (pf = g_dir_read_name(d))) {
		g_autofree char *dir = g_build_filename(db, pf, NULL), *contents = g4_menu_pkg_file(dir, "CONTENTS");
		g_autofree char *list = contents ? g_strconcat("\n", contents, "\n", NULL) : NULL;
		if (!list || !strstr(list, needle))
			continue;
		const char *v = pf;   /* (the version: after the name, from the first "-" and a digit: "1-r2") */
		while ((v = strchr(v, '-')) && !g_ascii_isdigit(v[1]))
			v++;
		const char *r = v ? strstr(v + 1, "-r") : NULL;   /* ("Version 1 (r2)", as the Mac writes a build) */
		pkg->version = !v ? NULL : r ? g_strdup_printf("Version %.*s (%s)", (int)(r - v - 1), v + 1, r + 1)
				   : g_strdup_printf("Version %s", v + 1);
		pkg->licence = g4_menu_pkg_file(dir, "LICENSE");
		pkg->what = g4_menu_pkg_file(dir, "DESCRIPTION");
		found = TRUE;
	}
	if (d)
		g_dir_close(d);
	return found;
}

/* (Gentoo's names for the licences GTK knows; any other is shown by its name) */
static GtkLicense g4_menu_licence(const char *l)
{
	static const struct { const char *name; GtkLicense gtk; } known[] = {
		{"GPL-2", GTK_LICENSE_GPL_2_0_ONLY}, {"GPL-2+", GTK_LICENSE_GPL_2_0}, {"GPL-3", GTK_LICENSE_GPL_3_0_ONLY},
		{"GPL-3+", GTK_LICENSE_GPL_3_0}, {"LGPL-2.1", GTK_LICENSE_LGPL_2_1_ONLY}, {"LGPL-2.1+", GTK_LICENSE_LGPL_2_1},
		{"LGPL-3", GTK_LICENSE_LGPL_3_0_ONLY}, {"LGPL-3+", GTK_LICENSE_LGPL_3_0}, {"MIT", GTK_LICENSE_MIT_X11},
		{"BSD", GTK_LICENSE_BSD_3}, {"BSD-2", GTK_LICENSE_BSD}, {"Apache-2.0", GTK_LICENSE_APACHE_2_0},
		{"MPL-2.0", GTK_LICENSE_MPL_2_0},
	};
	for (guint i = 0; l && i < G_N_ELEMENTS(known); i++)
		if (!strcmp(l, known[i].name))
			return known[i].gtk;
	return l && *l ? GTK_LICENSE_CUSTOM : GTK_LICENSE_UNKNOWN;
}

static void g4_menu_about(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)a;
	(void)p;
	static GtkWidget *shown;   /* (one at a time: asked again, it comes to the front) */
	GtkWindow *front = gtk_application_get_active_window(u);
	if (shown) {
		gtk_window_present(GTK_WINDOW(shown));
		return;
	}
	G4MenuPackage pkg = {NULL, NULL, NULL};
	g4_menu_package(&pkg);
	const char *icon = front ? gtk_window_get_icon_name(front) : NULL;
	if (!icon)
		icon = gtk_window_get_default_icon_name();
	g_autofree char *release = g_get_os_info(G_OS_INFO_KEY_PRETTY_NAME), *site = g_get_os_info(G_OS_INFO_KEY_HOME_URL);
	g_autofree char *part = g_strdup_printf("Part of %s", release ? release : "G4 Linux");
	g_autofree char *comments = pkg.what ? g_strdup_printf("%s\n\n%s", pkg.what, part) : g_strdup(part);
	GtkLicense lt = g4_menu_licence(pkg.licence);
	shown = g_object_new(GTK_TYPE_ABOUT_DIALOG, "program-name", g_get_application_name(), "version", pkg.version,
			     "logo-icon-name", icon ? icon : g_get_prgname(), "comments", comments, "license-type", lt,
			     "website", site ? site : "https://g4linux.com", "website-label", "g4linux.com", NULL);
	if (lt == GTK_LICENSE_CUSTOM)   /* (one GTK has no words for: its name) */
		gtk_about_dialog_set_license(GTK_ABOUT_DIALOG(shown), pkg.licence);
	if (front)
		gtk_window_set_transient_for(GTK_WINDOW(shown), front);
	gtk_window_set_application(GTK_WINDOW(shown), u);
	g_signal_connect(shown, "response", G_CALLBACK(gtk_widget_destroy), NULL);
	g_signal_connect(shown, "destroy", G_CALLBACK(gtk_widget_destroyed), &shown);
	gtk_window_present(GTK_WINDOW(shown));
	g_free(pkg.version);
	g_free(pkg.licence);
	g_free(pkg.what);
}

static void g4_menu_hide(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)a;
	(void)p;
	for (GList *l = gtk_application_get_windows(u); l; l = l->next)
		gtk_window_iconify(l->data);
}

static void g4_menu_quit(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)a;
	(void)p;
	for (GList *l = gtk_application_get_windows(u); l;) {
		GList *next = l->next;   /* (a window closed goes from the list) */
		gtk_window_close(l->data);
		l = next;
	}
}

static void g4_menu_minimise(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)a;
	(void)p;
	GtkWindow *w = gtk_application_get_active_window(u);
	if (w)
		gtk_window_iconify(w);
}

static void g4_menu_zoom(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)a;
	(void)p;
	GtkWindow *w = gtk_application_get_active_window(u);
	if (w && gtk_window_is_maximized(w))
		gtk_window_unmaximize(w);
	else if (w)
		gtk_window_maximize(w);
}

/* The menu part named NAME ("+Label", "name" in the table), for the program to fill. */
G_GNUC_UNUSED static GMenu *g4_menu_part(GtkApplication *app, const char *name)
{
	return g_object_get_data(G_OBJECT(app), name);
}

/* An item's key, as above. GTK sets every item's "accel" as its key when the menus are set (GTK 3's
 * gtk_application_set_menubar and _set_app_menu), so this comes after them, and takes away what isn't to be
 * set (a text field's keys, a key without Control, a program's own). */
static void g4_menu_key(GtkApplication *app, const char *action, const char *key, const char *label)
{
	const char *none[] = {NULL};
	if (!key || !action)
		return;
	gboolean set = key[0] == '<' && strcmp(label, "Cut") && strcmp(label, "Copy") && strcmp(label, "Paste") &&
		       strcmp(label, "Select All");
#ifdef G4MENU_OWN_KEYS
	set = set && (!strcmp(action, "app.hide") || !strcmp(action, "app.minimise"));
#endif
	if (!set) {
		gtk_application_set_accels_for_action(app, action, none);
		return;
	}
	char *cmd = NULL;
	if (g_str_has_prefix(key, "<Primary>"))   /* (Command as well: Super) */
		cmd = g_strconcat("<Super>", key + 9, NULL);
	const char *keys[] = {key, cmd, NULL};
	gtk_application_set_accels_for_action(app, action, keys);
	g_free(cmd);
}

/* The menu bar GTK draws in WIN when the desktop doesn't show it (NULL if not): for a program's tests */
static void g4_menu_bar_find(GtkWidget *w, gpointer out)
{
	if (GTK_IS_MENU_BAR(w))
		*(GtkWidget **)out = w;
	else if (GTK_IS_CONTAINER(w) && !*(GtkWidget **)out)
		gtk_container_forall(GTK_CONTAINER(w), g4_menu_bar_find, out);
}

G_GNUC_UNUSED static GtkWidget *g4_menu_bar_in(GtkWindow *win)
{
	GtkWidget *bar = NULL;
	if (win)
		gtk_container_forall(GTK_CONTAINER(win), g4_menu_bar_find, &bar);
	return bar;
}

static void g4_menus_set(GtkApplication *app, const G4Menu *m, int n)
{
	static const GActionEntry standard[] = {
		{"about", g4_menu_about, NULL, NULL, NULL, {0}}, {"hide", g4_menu_hide, NULL, NULL, NULL, {0}},
		{"quit", g4_menu_quit, NULL, NULL, NULL, {0}},
		{"minimise", g4_menu_minimise, NULL, NULL, NULL, {0}}, {"zoom", g4_menu_zoom, NULL, NULL, NULL, {0}},
		{"cut", g4_menu_edit, NULL, NULL, NULL, {0}}, {"copy", g4_menu_edit, NULL, NULL, NULL, {0}},
		{"paste", g4_menu_edit, NULL, NULL, NULL, {0}}, {"select-all", g4_menu_edit, NULL, NULL, NULL, {0}},
	};
	for (guint i = 0; i < G_N_ELEMENTS(standard); i++)
		if (!g_action_map_lookup_action(G_ACTION_MAP(app), standard[i].name))
			g_action_map_add_action_entries(G_ACTION_MAP(app), &standard[i], 1, app);
	GMenu *own = g_menu_new(), *bar = g_menu_new(), *section = NULL;
	GMenu *stack[4];
	int depth = 0, menus = 0;
	gboolean about = FALSE;   /* (the table's own About NAME, if it has one) */
	for (int i = 0; i < n; i++)
		about |= !g_strcmp0(m[i].action, "app.about");
	for (int i = 0; i < n; i++) {
		const char *l = m[i].label;
		if (!m[i].action && strcmp(l, "-") && strcmp(l, "}") && l[0] != '{' && l[0] != '=') {   /* a menu */
			GMenu *menu = menus++ ? g_menu_new() : g_object_ref(own);
			if (menus > 1)
				g_menu_append_submenu(bar, l, G_MENU_MODEL(menu));
			else if (!g_strcmp0(g_get_application_name(), g_get_prgname()))
				g_set_application_name(l);   /* (what the window's own menu bar calls it, elsewhere) */
			section = g_menu_new();
			g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
			if (menus == 1 && !about) {   /* About NAME, first, a line below it */
				g_autofree char *t = g_strdup_printf("About %s", l);
				g_menu_append(section, t, "app.about");
				g_object_unref(section);
				section = g_menu_new();
				g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
			}
			stack[0] = menu;
			depth = 0;
			g_object_unref(menu);
			g_object_unref(section);
		} else if (!strcmp(l, "-")) {                             /* a line: a new section */
			if (!g_menu_model_get_n_items(G_MENU_MODEL(section)))
				continue;                                 /* (one already begins here) */
			section = g_menu_new();
			g_menu_append_section(stack[depth], NULL, G_MENU_MODEL(section));
			g_object_unref(section);
		} else if (l[0] == '{' && depth < 3) {                      /* a submenu, given here */
			GMenu *sub = g_menu_new();
			g_menu_append_submenu(section, l + 1, G_MENU_MODEL(sub));
			stack[++depth] = sub;
			section = g_menu_new();
			g_menu_append_section(sub, NULL, G_MENU_MODEL(section));
			g_object_unref(sub);
			g_object_unref(section);
			if (m[i].action)
				g_object_set_data(G_OBJECT(app), m[i].action, sub);
		} else if (!strcmp(l, "}") && depth > 0) {
			depth--;
			/* (the rest of the menu above goes on in a section of its own) */
			section = g_menu_new();
			g_menu_append_section(stack[depth], NULL, G_MENU_MODEL(section));
			g_object_unref(section);
		} else if (l[0] == '=') {                                 /* items the program fills, here */
			GMenu *part = g_menu_new();
			g_menu_append_section(section, NULL, G_MENU_MODEL(part));
			g_object_set_data_full(G_OBJECT(app), m[i].action, g_object_ref(part), g_object_unref);
			g_object_unref(part);
		} else if (l[0] == '+') {                                 /* a submenu the program fills */
			GMenu *sub = g_menu_new();
			g_menu_append_submenu(section, l + 1, G_MENU_MODEL(sub));
			g_object_set_data_full(G_OBJECT(app), m[i].action, g_object_ref(sub), g_object_unref);
			g_object_unref(sub);
		} else {                                                  /* an item */
			GMenuItem *it = g_menu_item_new(l, m[i].action);
			if (m[i].key)
				g_menu_item_set_attribute(it, "accel", "s", m[i].key);
			g_menu_append_item(section, it);
			g_object_unref(it);
		}
	}
	gtk_application_set_app_menu(app, G_MENU_MODEL(own));
	gtk_application_set_menubar(app, G_MENU_MODEL(bar));
	g_object_unref(own);
	g_object_unref(bar);
	for (int i = 0; i < n; i++)   /* (the keys: after the menus, which set them all, as above) */
		if (m[i].action && m[i].key && !strchr("-{}+=", m[i].label[0]))
			g4_menu_key(app, m[i].action, m[i].key, m[i].label);
}

#endif
