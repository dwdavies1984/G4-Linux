/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-passwords: Passwords, G4 Linux's Keychain Access. The passwords kept in the login
 * keychain (g4-keychaind: websites, Mail, Calendar and Contacts) and the Wi-Fi networks iwd
 * knows: a list to search, each one's password shown or copied once the login password is
 * given again (checked by PAM through g4-lock-auth, as the lock screen checks it), or
 * deleted. A Wi-Fi password comes through g4-settings-helper, which asks for an
 * administrator's password itself (polkit), as the Mac's System keychain does.
 *
 *   g4-passwords                    the window
 *   g4-passwords --check-keychain   at login (g4-session): if the keychain's password isn't the
 *                                   login password, offers to update it or make a new one
 *
 * A password shown is held only in its field, and cleared when the selection moves or the
 * window closes; one copied is taken off the clipboard after a minute if it's still there. */
#include <gtk/gtk.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "kc-client.h"

/* (fixed when built: a test build may name stand-ins, an installed one never reads them
 * from its environment) */
#ifndef LOCK_AUTH
#define LOCK_AUTH "/usr/libexec/g4-lock-auth"
#endif
#ifndef HELPER
#define HELPER "/usr/libexec/g4-settings-helper"
#endif
#define CLIPBOARD_SECONDS 60

enum { C_ID, C_KIND, C_NAME, C_ACCOUNT, C_WHERE, C_DATE, C_MODIFIED, C_SERVICE, C_PATH, C_N };

typedef struct {
	GtkApplication *app;
	GtkWidget *win, *side, *search, *view, *bar, *bar_label, *bar_button, *empty;
	GtkWidget *detail, *d_name, *d_account, *d_where, *d_pw, *d_show, *d_copy, *d_delete, *padlock;
	GtkListStore *store;
	GtkTreeModel *filter, *sorted;   /* the view shows sorted, made from filter, made from store */
	const char *section;         /* NULL: all; else a kind */
	char *clip;                  /* what was copied, to take it back after a minute */
	guint clip_timer;
	gboolean showing_guard;      /* (the Show box set back by us, not the person) */
} P;

static P p;

/* ---- Words for what's kept ---- */

static const char *where_word(const char *kind)
{
	if (!g_strcmp0(kind, "web")) return "Website";
	if (!g_strcmp0(kind, "mail")) return "Mail";
	if (!g_strcmp0(kind, "account")) return "Calendar & Contacts";
	if (!g_strcmp0(kind, "wifi")) return "Wi-Fi";
	return kind;
}

/* A name for a row from the programs' own files: Mail's account, Calendar and Contacts' account. */
static void friendly(const char *kind, const char *service, char **name, char **account)
{
	*name = *account = NULL;
	if (!g_strcmp0(kind, "web")) {
		const char *h = strstr(service, "://");
		*name = g_strdup(h ? h + 3 : service);
		return;
	}
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_strcmp0(kind, "mail")) {
		g_autofree char *f = g_build_filename(g_get_user_config_dir(), "g4linux", "mail", "accounts.conf", NULL);
		g_autofree char *g = g_strdup_printf("account %s", service);
		if (g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL)) {
			*account = g_key_file_get_string(k, g, "Email", NULL);
			*name = g_key_file_get_string(k, g, "Description", NULL);
		}
	} else if (!g_strcmp0(kind, "account")) {
		g_autofree char *f = g_build_filename(g_get_user_config_dir(), "g4linux", "accounts.ini", NULL);
		if (g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL)) {
			*name = g_key_file_get_string(k, service, "name", NULL);
			*account = g_key_file_get_string(k, service, "user", NULL);
		}
	}
	if (!*name || !**name) {
		g_free(*name);
		*name = g_strdup(*account && **account ? *account : service);
	}
}

/* ---- The list ---- */

static void add_row(gint64 id, const char *kind, const char *service, const char *account, gint64 modified, const char *path)
{
	char *name = NULL, *acct = NULL;
	friendly(kind, service, &name, &acct);
	g_autofree char *date = NULL;
	if (modified > 0) {
		g_autoptr(GDateTime) t = g_date_time_new_from_unix_local(modified);
		date = g_date_time_format(t, "%-d %b %Y");
	}
	GtkTreeIter it;
	gtk_list_store_append(p.store, &it);
	gtk_list_store_set(p.store, &it, C_ID, id, C_KIND, kind, C_NAME, name,
			   C_ACCOUNT, acct && *acct ? acct : account, C_WHERE, where_word(kind),
			   C_DATE, date ? date : "", C_MODIFIED, modified, C_SERVICE, service, C_PATH, path, -1);
	g_free(name);
	g_free(acct);
}

/* The Wi-Fi networks iwd knows (with a password: "psk"), from its D-Bus objects. */
static void add_wifi(void)
{
	g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
	if (!bus)
		return;
	g_autoptr(GVariant) r = g_dbus_connection_call_sync(bus, "net.connman.iwd", "/", "org.freedesktop.DBus.ObjectManager",
							    "GetManagedObjects", NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
							    G_DBUS_CALL_FLAGS_NONE, 3000, NULL, NULL);
	if (!r)
		return;
	g_autoptr(GVariant) objs = g_variant_get_child_value(r, 0);
	GVariantIter it;
	const char *path;
	GVariant *ifaces;
	g_variant_iter_init(&it, objs);
	while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
		g_autoptr(GVariant) known = g_variant_lookup_value(ifaces, "net.connman.iwd.KnownNetwork", G_VARIANT_TYPE("a{sv}"));
		const char *name = NULL, *type = NULL;
		if (known && g_variant_lookup(known, "Name", "&s", &name) && g_variant_lookup(known, "Type", "&s", &type) &&
		    !g_strcmp0(type, "psk"))
			add_row(-1, "wifi", name, "", 0, path);
		g_variant_unref(ifaces);
	}
}

static void forget_shown(void);

static void update_bar(void)
{
	int st = kc_state();
	const char *msg = NULL, *btn = NULL;
	if (st == KC_NOSERVICE)
		msg = "Your login passwords aren't open in this session: only Wi-Fi passwords can be shown.";
	else if (st == KC_STATE_LOCKED || st == KC_STATE_NONE)
		msg = "Your login passwords are locked.", btn = "Unlock…";
	else if (st == KC_STATE_MISMATCH)
		msg = "Your login passwords are still locked with your old login password.", btn = "Update…";
	gtk_label_set_text(GTK_LABEL(p.bar_label), msg ? msg : "");
	gtk_button_set_label(GTK_BUTTON(p.bar_button), btn ? btn : "");
	gtk_widget_set_visible(p.bar_button, btn != NULL);
	gtk_widget_set_visible(p.bar, msg != NULL);
	GAction *lock = g_action_map_lookup_action(G_ACTION_MAP(p.app), "lock");
	g_simple_action_set_enabled(G_SIMPLE_ACTION(lock), st == KC_STATE_UNLOCKED);
	/* The toolbar's padlock: the login passwords' state, open or shut; a click changes it */
	if (p.padlock) {
		gboolean open = st == KC_STATE_UNLOCKED;
		gtk_widget_set_visible(p.padlock, st != KC_NOSERVICE);
		gtk_image_set_from_icon_name(GTK_IMAGE(gtk_button_get_image(GTK_BUTTON(p.padlock))),
					     open ? "changes-allow-symbolic" : "changes-prevent-symbolic", GTK_ICON_SIZE_BUTTON);
		gtk_widget_set_tooltip_text(p.padlock, open ? "Lock your login passwords" : "Unlock your login passwords");
	}
}

static void reload(void)
{
	forget_shown();
	gtk_list_store_clear(p.store);
	KcItem *items = NULL;
	size_t n = 0;
	if (kc_list(NULL, &items, &n) == KC_OK)
		for (size_t i = 0; i < n; i++)
			add_row(items[i].id, items[i].kind, items[i].service, items[i].account, items[i].modified, "");
	kc_items_free(items, n);
	add_wifi();
	update_bar();
}

static gboolean visible(GtkTreeModel *m, GtkTreeIter *it, gpointer u)
{
	(void)u;
	g_autofree char *kind = NULL, *name = NULL, *account = NULL, *where = NULL;
	gtk_tree_model_get(m, it, C_KIND, &kind, C_NAME, &name, C_ACCOUNT, &account, C_WHERE, &where, -1);
	if (p.section && g_strcmp0(kind, p.section))
		return FALSE;
	const char *q = gtk_entry_get_text(GTK_ENTRY(p.search));
	if (!*q)
		return TRUE;
	g_autofree char *needle = g_utf8_casefold(q, -1);
	const char *hay[] = {name, account, where};
	for (int i = 0; i < 3; i++) {
		g_autofree char *h = hay[i] ? g_utf8_casefold(hay[i], -1) : NULL;
		if (h && strstr(h, needle))
			return TRUE;
	}
	return FALSE;
}

/* Names in the person's alphabetical order (iCloud beside Instagram, not after Work). */
static int by_name(GtkTreeModel *m, GtkTreeIter *a, GtkTreeIter *b, gpointer u)
{
	int col = GPOINTER_TO_INT(u);
	g_autofree char *x = NULL, *y = NULL;
	gtk_tree_model_get(m, a, col, &x, -1);
	gtk_tree_model_get(m, b, col, &y, -1);
	g_autofree char *fx = g_utf8_casefold(x ? x : "", -1), *fy = g_utf8_casefold(y ? y : "", -1);
	int c = g_utf8_collate(fx, fy);
	return c ? c : g_strcmp0(x, y);
}

static gboolean selected(GtkTreeIter *it)
{
	GtkTreeModel *m;
	return gtk_tree_selection_get_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(p.view)), &m, it);
}

/* ---- The password: asked for, checked, fetched ---- */

static void wipe_entry(GtkWidget *e)
{
	/* the buffer's own copy goes when its text is replaced */
	gtk_entry_set_text(GTK_ENTRY(e), "");
}

/* A password asked for in a sheet over the window: a new string, or NULL. */
static char *ask_password(const char *title, const char *text, const char *ok_word)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(p.win), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_OTHER, GTK_BUTTONS_NONE, "%s", title);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", text);
	gtk_dialog_add_buttons(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL, ok_word, GTK_RESPONSE_OK, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(e), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_entry_set_placeholder_text(GTK_ENTRY(e), "Password");
	gtk_widget_set_margin_start(e, 12);
	gtk_widget_set_margin_end(e, 12);
	gtk_box_pack_end(GTK_BOX(gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(d))), e, FALSE, FALSE, 6);
	gtk_widget_show_all(d);
	gtk_widget_grab_focus(e);
	char *pw = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK ? g_strdup(gtk_entry_get_text(GTK_ENTRY(e))) : NULL;
	wipe_entry(e);
	gtk_widget_destroy(d);
	return pw;
}

static void free_pw(char *s)
{
	if (s) {
		explicit_bzero(s, strlen(s));
		g_free(s);
	}
}

/* The login password checked by PAM, through the lock screen's helper (it checks only its
 * caller's own): the password on its standard input, "ok" on its output. */
static gboolean login_password_ok(const char *pw)
{
	char *argv[] = {LOCK_AUTH, NULL};
	int in = -1, out = -1;
	GPid pid;
	if (!g_spawn_async_with_pipes(NULL, argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &pid, &in, &out, NULL, NULL))
		return FALSE;
	gboolean ok = write(in, pw, strlen(pw)) == (ssize_t)strlen(pw);
	close(in);
	GString *said = g_string_new(NULL);
	char buf[256];
	ssize_t n;
	while ((n = read(out, buf, sizeof buf)) > 0)
		g_string_append_len(said, buf, n);
	close(out);
	int status = 0;
	waitpid(pid, &status, 0);
	g_spawn_close_pid(pid);
	ok = ok && WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
	     (g_str_has_prefix(said->str, "ok") || strstr(said->str, "\nok"));
	g_string_free(said, TRUE);
	return ok;
}

static void say_error(const char *title, const char *text)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(p.win), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", title);
	if (text)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", text);
	gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
}

/* The selected row's password, after the login password (or, for Wi-Fi, an
 * administrator's, which polkit asks for). A new string the caller frees with free_pw. */
static char *fetch_secret(const char *why)
{
	GtkTreeIter it;
	if (!selected(&it))
		return NULL;
	gint64 id;
	g_autofree char *kind = NULL, *name = NULL, *service = NULL;
	gtk_tree_model_get(p.sorted, &it, C_ID, &id, C_KIND, &kind, C_NAME, &name, C_SERVICE, &service, -1);
	if (!g_strcmp0(kind, "wifi")) {
		char *argv[] = {"pkexec", HELPER, "wifi-password", service, NULL};
		char *out = NULL, *err = NULL;
		int status = 0;
		gboolean ran = g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err, &status, NULL);
		if (!ran || !g_spawn_check_wait_status(status, NULL)) {
			/* (126: the password dialog was cancelled) */
			if (ran && !(WIFEXITED(status) && (WEXITSTATUS(status) == 126 || WEXITSTATUS(status) == 127)))
				say_error("The password couldn't be shown.", err && *err ? g_strstrip(err) : NULL);
			free_pw(out);
			g_free(err);
			return NULL;
		}
		g_free(err);
		out[strcspn(out, "\n")] = 0;
		return out;
	}
	g_autofree char *text = g_strdup_printf("Passwords wants to %s the password for “%s”. Enter your login password to allow it.", why, name);
	char *pw = ask_password("Enter your login password", text, "Allow");
	if (!pw)
		return NULL;
	if (!login_password_ok(pw)) {
		free_pw(pw);
		say_error("That password is wrong.", NULL);
		return NULL;
	}
	int r = KC_OK;
	char *s = kc_get_id(id, &r);
	if (!s && r == KC_LOCKED && kc_unlock(pw) == KC_OK) {   /* (locked: the same password opens it) */
		update_bar();
		s = kc_get_id(id, &r);
	}
	free_pw(pw);
	if (!s) {
		say_error("The password couldn't be shown.", kc_strerror(r));
		return NULL;
	}
	char *copy = g_strdup(s);
	kc_free_secret(s);
	return copy;
}

static void forget_shown(void)
{
	p.showing_guard = TRUE;
	if (p.d_show)
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(p.d_show), FALSE);
	p.showing_guard = FALSE;
	if (p.d_pw) {
		wipe_entry(p.d_pw);
		gtk_entry_set_text(GTK_ENTRY(p.d_pw), "••••••••••");
		gtk_entry_set_visibility(GTK_ENTRY(p.d_pw), FALSE);
	}
}

static void on_show(GtkToggleButton *b, gpointer u)
{
	(void)u;
	if (p.showing_guard)
		return;
	if (!gtk_toggle_button_get_active(b)) {
		forget_shown();
		return;
	}
	char *s = fetch_secret("show");
	if (!s) {
		forget_shown();
		return;
	}
	gtk_entry_set_text(GTK_ENTRY(p.d_pw), s);
	gtk_entry_set_visibility(GTK_ENTRY(p.d_pw), TRUE);
	free_pw(s);
}

/* ---- Copy, delete ---- */

static gboolean clip_expire(gpointer u)
{
	(void)u;
	GtkClipboard *c = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
	g_autofree char *now = gtk_clipboard_wait_for_text(c);
	if (now && p.clip && !strcmp(now, p.clip))
		gtk_clipboard_set_text(c, "", 0);
	if (now)
		explicit_bzero(now, strlen(now));
	free_pw(p.clip);
	p.clip = NULL;
	p.clip_timer = 0;
	return G_SOURCE_REMOVE;
}

static void copy_password(void)
{
	char *s = fetch_secret("copy");
	if (!s)
		return;
	gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), s, -1);
	free_pw(p.clip);
	p.clip = s;
	if (p.clip_timer)
		g_source_remove(p.clip_timer);
	p.clip_timer = g_timeout_add_seconds(CLIPBOARD_SECONDS, clip_expire, NULL);
}

static void delete_selected(void)
{
	GtkTreeIter it;
	if (!selected(&it))
		return;
	gint64 id;
	g_autofree char *kind = NULL, *name = NULL, *path = NULL;
	gtk_tree_model_get(p.sorted, &it, C_ID, &id, C_KIND, &kind, C_NAME, &name, C_PATH, &path, -1);
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(p.win), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Delete the password for “%s”?", name);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s",
		!g_strcmp0(kind, "wifi") ? "Your Mac forgets this network: you'll need its password to join it again."
					 : "The program that kept it will ask for it again.");
	gtk_dialog_add_buttons(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL, "Delete", GTK_RESPONSE_OK, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);   /* (as Keychain Access's) */
	gtk_style_context_add_class(gtk_widget_get_style_context(gtk_dialog_get_widget_for_response(GTK_DIALOG(d), GTK_RESPONSE_OK)),
				    "destructive-action");
	gboolean yes = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK;
	gtk_widget_destroy(d);
	if (!yes)
		return;
	if (!g_strcmp0(kind, "wifi")) {
		g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
		g_autoptr(GError) e = NULL;
		g_autoptr(GVariant) r = bus ? g_dbus_connection_call_sync(bus, "net.connman.iwd", path, "net.connman.iwd.KnownNetwork",
									  "Forget", NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &e)
					    : NULL;
		if (!r)
			say_error("The network couldn't be forgotten.", e ? e->message : NULL);
	} else {
		int r = kc_delete_id(id);
		if (r != KC_OK)
			say_error("The password couldn't be deleted.", kc_strerror(r));
	}
	reload();
}

/* ---- Locking ---- */

static void unlock_or_update(void)
{
	int st = kc_state();
	if (st == KC_STATE_MISMATCH) {
		char *old = ask_password("Lock your passwords with your new login password",
					 "Enter the password you used to log in before, to lock your login passwords with your current one instead.",
					 "Update");
		if (old) {
			int r = kc_update(old);
			free_pw(old);
			if (r != KC_OK)
				say_error("Your login passwords weren't moved to your new login password.", kc_strerror(r));
		}
	} else if (st == KC_STATE_LOCKED || st == KC_STATE_NONE) {
		char *pw = ask_password("Unlock your login passwords", "Enter your login password.", "Unlock");
		if (pw) {
			int r = kc_unlock(pw);
			free_pw(pw);
			if (r != KC_OK)
				say_error("Your login passwords weren't unlocked.", kc_strerror(r));
		}
	}
	reload();
}

/* ---- The window ---- */

static void on_selection(GtkTreeSelection *s, gpointer u)
{
	(void)u;
	forget_shown();
	GtkTreeModel *m;
	GtkTreeIter it;
	gboolean any = gtk_tree_selection_get_selected(s, &m, &it);
	gtk_widget_set_sensitive(p.detail, any);
	g_autofree char *name = NULL, *account = NULL, *where = NULL;
	if (any)
		gtk_tree_model_get(m, &it, C_NAME, &name, C_ACCOUNT, &account, C_WHERE, &where, -1);
	gtk_label_set_text(GTK_LABEL(p.d_name), name ? name : "");
	gtk_label_set_text(GTK_LABEL(p.d_account), account && *account ? account : "—");
	gtk_label_set_text(GTK_LABEL(p.d_where), where ? where : "");
	GAction *c = g_action_map_lookup_action(G_ACTION_MAP(p.app), "copy-password");
	GAction *d = g_action_map_lookup_action(G_ACTION_MAP(p.app), "delete");
	g_simple_action_set_enabled(G_SIMPLE_ACTION(c), any);
	g_simple_action_set_enabled(G_SIMPLE_ACTION(d), any);
}

static void refilter(void)
{
	gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(p.filter));
	GtkTreeIter it;
	gboolean any = gtk_tree_model_get_iter_first(p.filter, &it);
	gtk_widget_set_visible(p.empty, !any);
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)e; (void)u;
	refilter();
}

static void on_section(GtkListBox *b, GtkListBoxRow *row, gpointer u)
{
	(void)b; (void)u;
	p.section = row ? g_object_get_data(G_OBJECT(row), "kind") : NULL;
	refilter();
}

static void act(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)v; (void)u;
	const char *n = g_action_get_name(G_ACTION(a));
	if (!strcmp(n, "copy-password"))
		copy_password();
	else if (!strcmp(n, "delete"))
		delete_selected();
	else if (!strcmp(n, "lock")) {
		kc_lock();
		reload();
	} else if (!strcmp(n, "unlock"))
		unlock_or_update();
	else if (!strcmp(n, "find"))
		gtk_widget_grab_focus(p.search);
	else if (!strcmp(n, "close") || !strcmp(n, "quit"))
		gtk_widget_destroy(p.win);
}

static GtkWidget *field(GtkGrid *g, int row, const char *title)
{
	GtkWidget *t = gtk_label_new(title), *v = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_label_set_xalign(GTK_LABEL(v), 0);
	gtk_label_set_selectable(GTK_LABEL(v), TRUE);
	gtk_label_set_ellipsize(GTK_LABEL(v), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(t), "key");
	gtk_style_context_add_class(gtk_widget_get_style_context(v), "value");
	gtk_grid_attach(g, t, 1, row, 1, 1);
	gtk_grid_attach(g, v, 2, row, 2, 1);
	return v;
}

static GtkWidget *section_row(const char *title, const char *kind, const char *icon)
{
	GtkWidget *row = gtk_list_box_row_new(), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_box_pack_start(GTK_BOX(box), gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU), FALSE, FALSE, 0);
	GtkWidget *l = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(row), box);
	g_object_set_data(G_OBJECT(row), "kind", (gpointer)kind);
	return row;
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	forget_shown();
	p.d_pw = NULL;
	p.d_show = NULL;
	if (p.clip_timer) {   /* (closing: the copy is taken back now rather than later) */
		g_source_remove(p.clip_timer);
		clip_expire(NULL);
	}
}

static const char CSS[] =
	/* The toolbar, sidebar and content are the theme's (.g4-toolbar, .g4-sidebar, .g4-content) */
	".g4passwords .g4-sidebar row { min-height: 24px; }"
	".g4passwords .summary { padding: 12px 18px 12px 16px; border-bottom: 1px solid @g4_separator; }"
	".g4passwords .summary .name { font-weight: 700; font-size: 13px; }"
	".g4passwords .summary .key { font-size: 11px; font-weight: 700; color: @g4_text_secondary; }"
	".g4passwords .summary .value { font-size: 11px; }"
	".g4passwords .password { font-family: monospace; min-height: 20px; }"
	/* (its box seen in Dark too: there a field's border is the content's own colour) */
	".g4passwords .summary .password { background-color: mix(@g4_content, @g4_search, 0.25);"
	" border-color: mix(@g4_border, @g4_text_tertiary, 0.4); }"
	".g4passwords treeview.view { -GtkTreeView-vertical-separator: 0; }"
	".g4passwords .empty { color: @g4_text_secondary; font-size: 15px; }";

/* The list's glyph for each kind kept */
static void kind_glyph(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer u)
{
	(void)c; (void)u;
	g_autofree char *kind = NULL;
	gtk_tree_model_get(m, it, C_KIND, &kind, -1);
	const char *icon = "dialog-password-symbolic";
	if (kind && !strcmp(kind, "wifi"))
		icon = "network-wireless-symbolic";
	else if (kind && !strcmp(kind, "mail"))
		icon = "mail-unread-symbolic";
	else if (kind && !strcmp(kind, "web"))
		icon = "web-browser-symbolic";
	else if (kind && !strcmp(kind, "account"))
		icon = "x-office-calendar-symbolic";
	g_object_set(r, "icon-name", icon, NULL);
}

/* g4-wm draws the title bar in the toolbar's colour, with no line between: one band. */
static void on_realize(GtkWidget *w, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(w), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}

static void on_padlock(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (kc_state() == KC_STATE_UNLOCKED) {
		kc_lock();
		reload();
	} else
		unlock_or_update();
}

static GtkWidget *tool_button(const char *icon, const char *tip, const char *action)
{
	GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
	return b;
}

static void build_window(void)
{
	p.win = gtk_application_window_new(p.app);
	gtk_window_set_title(GTK_WINDOW(p.win), "Passwords");
	gtk_window_set_default_size(GTK_WINDOW(p.win), 780, 500);
	gtk_style_context_add_class(gtk_widget_get_style_context(p.win), "g4passwords");
	g_signal_connect(p.win, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(p.win, "realize", G_CALLBACK(on_realize), NULL);
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(p.win), outer);

	/* The toolbar: Copy Password and Delete, the search field at the right (as Keychain Access's) */
	GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(tb), "g4-toolbar");
	p.padlock = gtk_button_new_from_icon_name("changes-prevent-symbolic", GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_focus_on_click(p.padlock, FALSE);
	gtk_widget_set_valign(p.padlock, GTK_ALIGN_CENTER);
	gtk_widget_set_no_show_all(p.padlock, TRUE);
	g_signal_connect(p.padlock, "clicked", G_CALLBACK(on_padlock), NULL);
	p.d_copy = tool_button("edit-copy-symbolic", "Copy Password (Cmd-C)", "app.copy-password");
	p.d_delete = tool_button("user-trash-symbolic", "Delete…", "app.delete");
	gtk_box_pack_start(GTK_BOX(tb), p.d_copy, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), p.d_delete, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), p.padlock, FALSE, FALSE, 10);
	p.search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(p.search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(p.search), 20);
	gtk_widget_set_valign(p.search, GTK_ALIGN_CENTER);
	g_signal_connect(p.search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_end(GTK_BOX(tb), p.search, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), tb, FALSE, FALSE, 0);

	/* the locked (or mismatched) keychain, said along the top */
	p.bar = gtk_info_bar_new();
	p.bar_label = gtk_label_new("");
	p.bar_button = gtk_button_new_with_label("Unlock…");
	g_signal_connect_swapped(p.bar_button, "clicked", G_CALLBACK(unlock_or_update), NULL);
	gtk_container_add(GTK_CONTAINER(gtk_info_bar_get_content_area(GTK_INFO_BAR(p.bar))), p.bar_label);
	gtk_box_pack_end(GTK_BOX(gtk_info_bar_get_content_area(GTK_INFO_BAR(p.bar))), p.bar_button, FALSE, FALSE, 0);
	gtk_info_bar_set_message_type(GTK_INFO_BAR(p.bar), GTK_MESSAGE_WARNING);
	gtk_widget_show(p.bar_label);   /* (the bar itself is shown only when there's something to say) */
	gtk_widget_set_no_show_all(p.bar, TRUE);
	gtk_box_pack_start(GTK_BOX(outer), p.bar, FALSE, FALSE, 0);

	GtkWidget *panes = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(outer), panes, TRUE, TRUE, 0);

	/* the sidebar: what kind */
	GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(side), "g4-sidebar");
	gtk_widget_set_size_request(side, 190, -1);
	GtkWidget *head = gtk_label_new("Category");
	gtk_label_set_xalign(GTK_LABEL(head), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(head), "g4-sidebar-heading");
	gtk_box_pack_start(GTK_BOX(side), head, FALSE, FALSE, 0);
	p.side = gtk_list_box_new();
	gtk_list_box_insert(GTK_LIST_BOX(p.side), section_row("All Passwords", NULL, "dialog-password-symbolic"), -1);
	gtk_list_box_insert(GTK_LIST_BOX(p.side), section_row("Websites", "web", "web-browser-symbolic"), -1);
	gtk_list_box_insert(GTK_LIST_BOX(p.side), section_row("Mail", "mail", "mail-unread-symbolic"), -1);
	gtk_list_box_insert(GTK_LIST_BOX(p.side), section_row("Calendar & Contacts", "account", "x-office-calendar-symbolic"), -1);
	gtk_list_box_insert(GTK_LIST_BOX(p.side), section_row("Wi-Fi", "wifi", "network-wireless-symbolic"), -1);
	g_signal_connect(p.side, "row-selected", G_CALLBACK(on_section), NULL);
	gtk_box_pack_start(GTK_BOX(side), p.side, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(panes), side, FALSE, FALSE, 0);

	/* the chosen one at the top (its key, name, kind, account and password), the list under it */
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(right), "g4-content");
	gtk_box_pack_start(GTK_BOX(panes), right, TRUE, TRUE, 0);
	GtkWidget *grid = gtk_grid_new();
	p.detail = grid;
	gtk_style_context_add_class(gtk_widget_get_style_context(grid), "summary");
	gtk_grid_set_row_spacing(GTK_GRID(grid), 3);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
	/* Our padlock (g4-passwords.svg, in hicolor), or the theme's password picture where it isn't
	 * installed. Asked for by one name: given both, GTK takes whichever the first theme has, and
	 * the theme ahead of hicolor has dialog-password. */
	GtkWidget *key = gtk_image_new_from_icon_name(gtk_icon_theme_has_icon(gtk_icon_theme_get_default(), "g4-passwords")
						      ? "g4-passwords" : "dialog-password", GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(key), 48);
	gtk_widget_set_valign(key, GTK_ALIGN_START);
	gtk_widget_set_margin_end(key, 6);
	gtk_grid_attach(GTK_GRID(grid), key, 0, 0, 1, 4);
	p.d_name = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(p.d_name), 0);
	gtk_label_set_ellipsize(GTK_LABEL(p.d_name), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(p.d_name), "name");
	gtk_grid_attach(GTK_GRID(grid), p.d_name, 1, 0, 3, 1);
	p.d_where = field(GTK_GRID(grid), 1, "Kind:");
	p.d_account = field(GTK_GRID(grid), 2, "Account:");
	GtkWidget *pt = gtk_label_new("Password:");
	gtk_label_set_xalign(GTK_LABEL(pt), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(pt), "key");
	gtk_grid_attach(GTK_GRID(grid), pt, 1, 3, 1, 1);
	p.d_pw = gtk_entry_new();
	gtk_editable_set_editable(GTK_EDITABLE(p.d_pw), FALSE);
	gtk_entry_set_width_chars(GTK_ENTRY(p.d_pw), 22);
	gtk_widget_set_hexpand(p.d_pw, FALSE);
	gtk_style_context_add_class(gtk_widget_get_style_context(p.d_pw), "password");
	gtk_grid_attach(GTK_GRID(grid), p.d_pw, 2, 3, 1, 1);
	p.d_show = gtk_check_button_new_with_label("Show password");
	g_signal_connect(p.d_show, "toggled", G_CALLBACK(on_show), NULL);
	gtk_grid_attach(GTK_GRID(grid), p.d_show, 3, 3, 1, 1);
	gtk_box_pack_start(GTK_BOX(right), grid, FALSE, FALSE, 0);

	p.store = gtk_list_store_new(C_N, G_TYPE_INT64, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
				     G_TYPE_STRING, G_TYPE_INT64, G_TYPE_STRING, G_TYPE_STRING);
	p.filter = gtk_tree_model_filter_new(GTK_TREE_MODEL(p.store), NULL);
	gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(p.filter), visible, NULL, NULL);
	GtkTreeModel *sorted = gtk_tree_model_sort_new_with_model(p.filter);
	for (int c = C_NAME; c <= C_WHERE; c++)
		gtk_tree_sortable_set_sort_func(GTK_TREE_SORTABLE(sorted), c, by_name, GINT_TO_POINTER(c), NULL);
	gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(sorted), C_NAME, GTK_SORT_ASCENDING);
	p.view = gtk_tree_view_new_with_model(sorted);
	p.sorted = sorted;   /* (the selection's iters are this one's) */
	const struct { const char *title; int col, sort; } cols[] = {
		{"Name", C_NAME, C_NAME}, {"Account", C_ACCOUNT, C_ACCOUNT}, {"Kind", C_WHERE, C_WHERE}, {"Date Modified", C_DATE, C_MODIFIED},
	};
	for (size_t i = 0; i < G_N_ELEMENTS(cols); i++) {
		GtkCellRenderer *r = gtk_cell_renderer_text_new();
		g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
		GtkTreeViewColumn *c = gtk_tree_view_column_new();
		gtk_tree_view_column_set_title(c, cols[i].title);
		if (!i) {   /* (a glyph for its kind, before its name) */
			GtkCellRenderer *g = gtk_cell_renderer_pixbuf_new();
			g_object_set(g, "xpad", 2, NULL);
			gtk_tree_view_column_pack_start(c, g, FALSE);
			gtk_tree_view_column_set_cell_data_func(c, g, kind_glyph, NULL, NULL);
		}
		gtk_tree_view_column_pack_start(c, r, TRUE);
		gtk_tree_view_column_add_attribute(c, r, "text", cols[i].col);
		gtk_tree_view_column_set_resizable(c, TRUE);
		gtk_tree_view_column_set_expand(c, i < 2);
		/* (they fit the list's width: no scrolling sideways) */
		gtk_tree_view_column_set_sizing(c, GTK_TREE_VIEW_COLUMN_FIXED);
		gtk_tree_view_column_set_fixed_width(c, i == 0 ? 170 : i == 1 ? 130 : i == 2 ? 120 : 140);
		if (cols[i].col == C_WHERE)
			gtk_tree_view_column_set_min_width(c, 100);
		gtk_tree_view_column_set_sort_column_id(c, cols[i].sort);
		gtk_tree_view_append_column(GTK_TREE_VIEW(p.view), c);
	}
	g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(p.view)), "changed", G_CALLBACK(on_selection), NULL);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(scroll), p.view);
	GtkWidget *overlay = gtk_overlay_new();
	gtk_container_add(GTK_CONTAINER(overlay), scroll);
	p.empty = gtk_label_new("No Passwords");
	gtk_style_context_add_class(gtk_widget_get_style_context(p.empty), "empty");
	gtk_widget_set_no_show_all(p.empty, TRUE);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), p.empty);
	gtk_box_pack_start(GTK_BOX(right), overlay, TRUE, TRUE, 0);

	gtk_widget_show_all(p.win);
	gtk_list_box_select_row(GTK_LIST_BOX(p.side), gtk_list_box_get_row_at_index(GTK_LIST_BOX(p.side), 0));
	forget_shown();
	gtk_widget_set_sensitive(p.detail, FALSE);
	reload();
	refilter();
}

/* The menus (shown in the menu bar), each shortcut given in the menu too. */
static void build_menus(void)
{
	const GActionEntry acts[] = {
		{"copy-password", act, NULL, NULL, NULL, {0}}, {"delete", act, NULL, NULL, NULL, {0}},
		{"lock", act, NULL, NULL, NULL, {0}}, {"unlock", act, NULL, NULL, NULL, {0}},
		{"find", act, NULL, NULL, NULL, {0}}, {"close", act, NULL, NULL, NULL, {0}}, {"quit", act, NULL, NULL, NULL, {0}},
	};
	g_action_map_add_action_entries(G_ACTION_MAP(p.app), acts, G_N_ELEMENTS(acts), NULL);
	const struct { const char *menu, *label, *action, *accel; } items[] = {
		{"File", "Close Window", "app.close", "<Primary>w"},
		{"Edit", "Copy Password", "app.copy-password", "<Primary><Shift>c"},
		{"Edit", "Delete…", "app.delete", NULL},
		{"Edit", "Find", "app.find", "<Primary>f"},
		{"File", "Lock Login Passwords", "app.lock", NULL},   /* (⌃⌘Q is the shell's Lock Screen) */
		{"File", "Unlock Login Passwords…", "app.unlock", NULL},
	};
	GMenu *bar = g_menu_new();
	const char *menus[] = {"File", "Edit"};
	for (size_t m = 0; m < G_N_ELEMENTS(menus); m++) {
		GMenu *sub = g_menu_new();
		for (size_t i = 0; i < G_N_ELEMENTS(items); i++) {
			if (strcmp(items[i].menu, menus[m]))
				continue;
			GMenuItem *it = g_menu_item_new(items[i].label, items[i].action);
			if (items[i].accel) {
				g_menu_item_set_attribute(it, "accel", "s", items[i].accel);
				const char *a[] = {items[i].accel, NULL};
				gtk_application_set_accels_for_action(p.app, items[i].action, a);
			}
			g_menu_append_item(sub, it);
			g_object_unref(it);
		}
		g_menu_append_submenu(bar, menus[m], G_MENU_MODEL(sub));
		g_object_unref(sub);
	}
	gtk_application_set_menubar(p.app, G_MENU_MODEL(bar));
	g_object_unref(bar);
	GMenu *own = g_menu_new();
	g_menu_append(own, "Quit Passwords", "app.quit");
	const char *q[] = {"<Primary>q", NULL};
	gtk_application_set_accels_for_action(p.app, "app.quit", q);
	gtk_application_set_app_menu(p.app, G_MENU_MODEL(own));
	g_object_unref(own);
}

static void activate(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	if (p.win) {
		gtk_window_present(GTK_WINDOW(p.win));
		return;
	}
	build_menus();
	build_window();
}

/* At login: the keychain's password isn't the login password (changed elsewhere, as
 * root's passwd). As the Mac asks: update it (with the old password), make a new one, or
 * carry on with it locked. */
static int check_keychain(void)
{
	if (kc_state() != KC_STATE_MISMATCH)
		return 0;
	gtk_init(NULL, NULL);
	for (;;) {
		GtkWidget *d = gtk_message_dialog_new(NULL, 0, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
						      "Your login passwords couldn't be unlocked.");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s",
			"Your login password has changed since your saved passwords were last opened. Lock them with your new "
			"login password (you'll need the old one), or start again with none: the old ones are kept aside.");
		gtk_window_set_title(GTK_WINDOW(d), "Passwords");
		gtk_window_set_keep_above(GTK_WINDOW(d), TRUE);
		gtk_dialog_add_buttons(GTK_DIALOG(d), "Continue", GTK_RESPONSE_CANCEL, "Start Again", 1,
				       "Update", GTK_RESPONSE_OK, NULL);
		gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
		GtkWidget *e = gtk_entry_new(), *el = gtk_label_new("Your old login password:");
		gtk_label_set_xalign(GTK_LABEL(el), 0);
		gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
		gtk_entry_set_placeholder_text(GTK_ENTRY(e), "Old password");
		gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
		GtkWidget *area = gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(d));
		gtk_box_pack_start(GTK_BOX(area), el, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(area), e, FALSE, FALSE, 0);
		gtk_widget_show_all(d);
		gtk_widget_grab_focus(e);
		int r = gtk_dialog_run(GTK_DIALOG(d));
		char *old = g_strdup(gtk_entry_get_text(GTK_ENTRY(e)));
		wipe_entry(e);
		gtk_widget_destroy(d);
		int rc = KC_OK;
		if (r == GTK_RESPONSE_OK)
			rc = kc_update(old);
		else if (r == 1)
			rc = kc_reset();
		free_pw(old);
		if (r != GTK_RESPONSE_OK && r != 1)
			return 0;
		if (rc == KC_OK)
			return 0;
		/* a wrong old password: asked again */
	}
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--check-keychain")) {
		g_set_application_name("Passwords");
		return check_keychain();
	}
	g_set_application_name("Passwords");
	gtk_window_set_default_icon_name("g4-passwords");   /* (its windows' picture, in the Dock as it runs) */
	p.app = gtk_application_new("org.g4linux.Passwords", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(p.app, "activate", G_CALLBACK(activate), NULL);
	int r = g_application_run(G_APPLICATION(p.app), argc, argv);
	g_object_unref(p.app);
	return r;
}
