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
		{"hide", g4_menu_hide, NULL, NULL, NULL, {0}}, {"quit", g4_menu_quit, NULL, NULL, NULL, {0}},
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
