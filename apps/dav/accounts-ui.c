/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Accounts pane of Calendar's and Contacts' settings, and adding an account:
 * choose iCloud, Fastmail, Google or another server, give the user name and an app
 * password, and sign in (in a thread: the window never waits on the network). */
#include <gtk/gtk.h>
#include "dav.h"

#include <string.h>

typedef void (*ChangedFn)(const char *account_id, gpointer user);

/* ---- Signing in, in a thread ---- */

typedef struct {
	Account *a;
	char *password;
	DavKind kind;
	int found[2];
	char *error;
} Check;

static void check_free(Check *c)
{
	account_free(c->a);
	if (c->password)
		memset(c->password, 0, strlen(c->password));
	g_free(c->password);
	g_free(c->error);
	g_free(c);
}

static void check_thread(GTask *task, gpointer src, gpointer data, GCancellable *cancel)
{
	(void)src; (void)cancel;
	Check *c = data;
	DavClient *client = dav_client_new(c->a, c->password);
	for (int k = DAV_CALDAV; k <= DAV_CARDDAV; k++) {
		gboolean use = k == DAV_CALDAV ? c->a->calendars && *c->a->caldav : c->a->contacts && *c->a->carddav;
		if (!use)
			continue;
		GError *e = NULL;
		GPtrArray *found = dav_discover(client, k, &e);
		if (!found) {
			/* The service this program is for must work; the other is turned off. */
			if (k == (int)c->kind || e->code == DAV_ERR_AUTH) {
				c->error = g_strdup(e->message);
				g_error_free(e);
				break;
			}
			g_error_free(e);
			if (k == DAV_CALDAV)
				c->a->calendars = FALSE;
			else
				c->a->contacts = FALSE;
			continue;
		}
		c->found[k] = (int)found->len;
		g_ptr_array_unref(found);
	}
	dav_client_free(client);
	g_task_return_boolean(task, TRUE);
}

/* ---- Adding an account ---- */

typedef struct {
	GtkWidget *dlg, *stack;
	GtkWidget *name, *user, *pass, *caldav, *carddav, *use_cal, *use_card;
	GtkWidget *help, *status, *spinner, *ok, *back;
	GtkWidget *server_rows;
	Provider provider;
	DavKind kind;
	ChangedFn changed;
	gpointer user_data;
	gboolean busy, insecure_ok;
} Add;

static GtkWidget *label(const char *text, gboolean right)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), right ? 1 : 0);
	return l;
}

static void set_busy(Add *ad, gboolean busy, const char *msg, gboolean error)
{
	ad->busy = busy;
	gtk_widget_set_sensitive(ad->ok, !busy);
	gtk_widget_set_sensitive(ad->back, !busy);
	if (busy)
		gtk_spinner_start(GTK_SPINNER(ad->spinner));
	else
		gtk_spinner_stop(GTK_SPINNER(ad->spinner));
	gtk_widget_set_visible(ad->spinner, busy);
	gtk_label_set_text(GTK_LABEL(ad->status), msg ? msg : "");
	GtkStyleContext *sc = gtk_widget_get_style_context(ad->status);
	if (error)
		gtk_style_context_add_class(sc, "error");
	else
		gtk_style_context_remove_class(sc, "error");
}

static void checked(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)src;
	Add *ad = data;
	Check *c = g_task_get_task_data(G_TASK(res));
	if (!ad->dlg) {                 /* closed meanwhile */
		g_free(ad);
		return;
	}
	if (c->error) {
		set_busy(ad, FALSE, c->error, TRUE);
		return;
	}
	if (c->kind == DAV_CALDAV ? !c->found[DAV_CALDAV] && c->a->calendars : !c->found[DAV_CARDDAV] && c->a->contacts) {
		set_busy(ad, FALSE, c->kind == DAV_CALDAV ? "Signed in, but there are no calendars on this account."
							  : "Signed in, but there's no address book on this account.", TRUE);
		return;
	}
	GError *err = NULL;
	g_autoptr(GPtrArray) list = accounts_load();
	g_ptr_array_add(list, account_copy(c->a));
	if (!password_set(c->a->id, c->password, &err) || !accounts_save(list, &err)) {
		set_busy(ad, FALSE, err->message, TRUE);
		g_error_free(err);
		return;
	}
	g_autofree char *id = g_strdup(c->a->id);
	ChangedFn fn = ad->changed;
	gpointer user = ad->user_data;
	gtk_widget_destroy(ad->dlg);
	if (fn)
		fn(id, user);
}

static gboolean is_loopback_url(const char *url)
{
	g_autoptr(GUri) u = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
	const char *h = u ? g_uri_get_host(u) : NULL;
	return h && (!g_ascii_strcasecmp(h, "localhost") || g_str_has_prefix(h, "127.") || !strcmp(h, "::1"));
}

/* "dav.example.com" -> "https://dav.example.com/" */
static char *tidy_url(const char *in)
{
	g_autofree char *s = g_strstrip(g_strdup(in));
	if (!*s)
		return g_strdup("");
	if (!strstr(s, "://"))
		return g_strconcat("https://", s, strchr(s, '/') ? "" : "/", NULL);
	return g_strdup(s);
}

static void on_sign_in(GtkButton *b, Add *ad)
{
	(void)b;
	if (ad->busy)
		return;
	const char *user = gtk_entry_get_text(GTK_ENTRY(ad->user));
	const char *pass = gtk_entry_get_text(GTK_ENTRY(ad->pass));
	if (!*user || !*pass) {
		set_busy(ad, FALSE, "Type your user name and an app password.", TRUE);
		return;
	}
	Account *a = account_new(ad->provider);
	g_free(a->name);
	const char *nm = gtk_entry_get_text(GTK_ENTRY(ad->name));
	a->name = g_strdup(*nm ? nm : provider_name(ad->provider));
	g_free(a->user);
	a->user = g_strstrip(g_strdup(user));
	a->calendars = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ad->use_cal));
	a->contacts = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ad->use_card));
	if (ad->provider == PROV_OTHER) {
		g_free(a->caldav);
		g_free(a->carddav);
		a->caldav = tidy_url(gtk_entry_get_text(GTK_ENTRY(ad->caldav)));
		a->carddav = tidy_url(gtk_entry_get_text(GTK_ENTRY(ad->carddav)));
		/* One server for both is usual: fill in the other. */
		if (!*a->carddav && a->contacts) {
			g_free(a->carddav);
			a->carddav = g_strdup(a->caldav);
		}
		if (!*a->caldav && a->calendars) {
			g_free(a->caldav);
			a->caldav = g_strdup(a->carddav);
		}
		if (!*a->caldav && !*a->carddav) {
			set_busy(ad, FALSE, "Type the server's address.", TRUE);
			account_free(a);
			return;
		}
		const char *urls[2] = {a->caldav, a->carddav};
		for (int i = 0; i < 2 && !ad->insecure_ok; i++) {
			if (!g_str_has_prefix(urls[i], "http://") || is_loopback_url(urls[i]))
				continue;
			GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(ad->dlg), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
							      GTK_BUTTONS_NONE, "Send your password without encryption?");
			gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m),
				"%s begins with http://, not https://, so your password, calendars and contacts would "
				"cross the network where others could read them. Use https:// if the server offers it.", urls[i]);
			gtk_dialog_add_button(GTK_DIALOG(m), "Cancel", GTK_RESPONSE_CANCEL);
			gtk_dialog_add_button(GTK_DIALOG(m), "Use It Anyway", GTK_RESPONSE_ACCEPT);
			int r = gtk_dialog_run(GTK_DIALOG(m));
			gtk_widget_destroy(m);
			if (r != GTK_RESPONSE_ACCEPT) {
				account_free(a);
				return;
			}
			ad->insecure_ok = TRUE;
		}
		a->insecure_ok = ad->insecure_ok;
		/* No description: the server's name ("dav.example.com"). */
		if (!*nm) {
			g_autoptr(GUri) u = g_uri_parse(*a->caldav ? a->caldav : a->carddav, G_URI_FLAGS_NONE, NULL);
			if (u && g_uri_get_host(u)) {
				g_free(a->name);
				a->name = g_strdup(g_uri_get_host(u));
			}
		}
	}
	if (ad->kind == DAV_CALDAV && !a->calendars)
		a->calendars = TRUE;
	if (ad->kind == DAV_CARDDAV && !a->contacts)
		a->contacts = TRUE;
	Check *c = g_new0(Check, 1);
	c->a = a;
	c->password = g_strdup(pass);
	c->kind = ad->kind;
	set_busy(ad, TRUE, "Signing in…", FALSE);
	GTask *task = g_task_new(NULL, NULL, checked, ad);
	g_task_set_task_data(task, c, (GDestroyNotify)check_free);
	g_task_run_in_thread(task, check_thread);
	g_object_unref(task);
}

static void on_destroy(GtkWidget *w, Add *ad)
{
	(void)w;
	ad->dlg = NULL;
	if (!ad->busy)
		g_free(ad);
	/* (if busy, checked() frees it when the thread is done) */
}

static void show_form(Add *ad, Provider p)
{
	ad->provider = p;
	gtk_entry_set_text(GTK_ENTRY(ad->name), p == PROV_OTHER ? "" : provider_name(p));
	gtk_entry_set_placeholder_text(GTK_ENTRY(ad->name), p == PROV_OTHER ? "Work, Home…" : provider_name(p));
	gtk_entry_set_placeholder_text(GTK_ENTRY(ad->user), p == PROV_OTHER ? "User name" : "name@example.com");
	const char *help = provider_help(p);
	gtk_label_set_text(GTK_LABEL(ad->help), help ? help :
		"Type the address of your server (for example https://dav.example.com/). Most servers "
		"keep calendars and contacts at one address; give a second only if yours doesn't.");
	gtk_widget_set_visible(ad->server_rows, p == PROV_OTHER);
	gtk_stack_set_visible_child_name(GTK_STACK(ad->stack), "form");
	gtk_widget_show(ad->back);
	gtk_widget_show(ad->ok);
	gtk_widget_grab_default(ad->ok);        /* Return signs in (it was hidden till now) */
	gtk_window_set_title(GTK_WINDOW(ad->dlg), provider_name(p));
	gtk_widget_grab_focus(ad->user);
}

static void on_provider(GtkButton *b, Add *ad)
{
	show_form(ad, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "provider")));
}

static void on_back(GtkButton *b, Add *ad)
{
	(void)b;
	set_busy(ad, FALSE, NULL, FALSE);
	gtk_stack_set_visible_child_name(GTK_STACK(ad->stack), "providers");
	gtk_widget_hide(ad->back);
	gtk_widget_hide(ad->ok);
	gtk_window_set_title(GTK_WINDOW(ad->dlg), "Add an Account");
}

static void on_response(GtkDialog *d, int response, Add *ad)
{
	(void)ad;
	if (response == GTK_RESPONSE_CANCEL || response == GTK_RESPONSE_DELETE_EVENT)
		gtk_widget_destroy(GTK_WIDGET(d));
}

static GtkWidget *provider_button(Add *ad, Provider p, const char *sub)
{
	GtkWidget *b = gtk_button_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
	GtkWidget *t = gtk_label_new(NULL);
	g_autofree char *mk = g_markup_printf_escaped("<span size='large' weight='600'>%s</span>", provider_name(p));
	gtk_label_set_markup(GTK_LABEL(t), mk);
	gtk_box_pack_start(GTK_BOX(box), t, FALSE, FALSE, 0);
	GtkWidget *s = gtk_label_new(sub);
	gtk_style_context_add_class(gtk_widget_get_style_context(s), "dim-label");
	gtk_box_pack_start(GTK_BOX(box), s, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(b), box);
	gtk_widget_set_size_request(b, 300, 52);
	g_object_set_data(G_OBJECT(b), "provider", GINT_TO_POINTER(p));
	g_signal_connect(b, "clicked", G_CALLBACK(on_provider), ad);
	return b;
}

void accounts_add_dialog(GtkWindow *parent, DavKind kind, ChangedFn changed, gpointer user)
{
	Add *ad = g_new0(Add, 1);
	ad->kind = kind;
	ad->changed = changed;
	ad->user_data = user;
	ad->dlg = gtk_dialog_new();
	gtk_window_set_title(GTK_WINDOW(ad->dlg), "Add an Account");
	gtk_window_set_transient_for(GTK_WINDOW(ad->dlg), parent);
	gtk_window_set_modal(GTK_WINDOW(ad->dlg), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(ad->dlg), FALSE);
	gtk_window_set_destroy_with_parent(GTK_WINDOW(ad->dlg), TRUE);
	g_signal_connect(ad->dlg, "destroy", G_CALLBACK(on_destroy), ad);

	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(ad->dlg));
	gtk_container_set_border_width(GTK_CONTAINER(area), 16);
	ad->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(ad->stack), GTK_STACK_TRANSITION_TYPE_NONE);
	gtk_stack_set_vhomogeneous(GTK_STACK(ad->stack), FALSE);
	gtk_box_pack_start(GTK_BOX(area), ad->stack, TRUE, TRUE, 0);

	/* Which provider. */
	GtkWidget *list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	GtkWidget *intro = label(kind == DAV_CALDAV ? "Choose where your calendars are kept:"
						    : "Choose where your contacts are kept:", FALSE);
	gtk_widget_set_margin_bottom(intro, 4);
	gtk_box_pack_start(GTK_BOX(list), intro, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(list), provider_button(ad, PROV_ICLOUD, "Apple's: with an app-specific password"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(list), provider_button(ad, PROV_FASTMAIL, "With an app password"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(list), provider_button(ad, PROV_GOOGLE, "Google Calendar and Google Contacts"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(list), provider_button(ad, PROV_OTHER, "Nextcloud, Radicale, Baïkal, mailbox.org and others"), FALSE, FALSE, 0);
	gtk_stack_add_named(GTK_STACK(ad->stack), list, "providers");

	/* The details. */
	GtkWidget *form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
	ad->name = gtk_entry_new();
	ad->user = gtk_entry_new();
	ad->pass = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(ad->pass), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(ad->pass), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_placeholder_text(GTK_ENTRY(ad->pass), "App password");
	gtk_entry_set_activates_default(GTK_ENTRY(ad->pass), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(ad->user), 30);
	gtk_grid_attach(GTK_GRID(grid), label("Description:", TRUE), 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), ad->name, 1, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), label("User name:", TRUE), 0, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), ad->user, 1, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), label("Password:", TRUE), 0, 2, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), ad->pass, 1, 2, 1, 1);
	gtk_box_pack_start(GTK_BOX(form), grid, FALSE, FALSE, 0);

	ad->server_rows = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(ad->server_rows), 8);
	gtk_grid_set_column_spacing(GTK_GRID(ad->server_rows), 10);
	ad->caldav = gtk_entry_new();
	ad->carddav = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(ad->caldav), "https://dav.example.com/");
	gtk_entry_set_placeholder_text(GTK_ENTRY(ad->carddav), "The same, unless it's elsewhere");
	gtk_entry_set_width_chars(GTK_ENTRY(ad->caldav), 30);
	gtk_entry_set_activates_default(GTK_ENTRY(ad->caldav), TRUE);
	gtk_entry_set_activates_default(GTK_ENTRY(ad->carddav), TRUE);
	gtk_entry_set_activates_default(GTK_ENTRY(ad->user), TRUE);
	GtkWidget *l1 = label("Server:", TRUE), *l2 = label("Contacts server:", TRUE);
	gtk_grid_attach(GTK_GRID(ad->server_rows), l1, 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(ad->server_rows), ad->caldav, 1, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(ad->server_rows), l2, 0, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(ad->server_rows), ad->carddav, 1, 1, 1, 1);
	/* Line the two grids' labels up. */
	GtkSizeGroup *sg = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
	gtk_size_group_add_widget(sg, gtk_grid_get_child_at(GTK_GRID(grid), 0, 0));
	gtk_size_group_add_widget(sg, l1);
	gtk_size_group_add_widget(sg, l2);
	g_object_unref(sg);
	gtk_box_pack_start(GTK_BOX(form), ad->server_rows, FALSE, FALSE, 0);

	GtkWidget *uses = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	ad->use_cal = gtk_check_button_new_with_label("Calendars");
	ad->use_card = gtk_check_button_new_with_label("Contacts");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ad->use_cal), TRUE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ad->use_card), TRUE);
	gtk_widget_set_sensitive(kind == DAV_CALDAV ? ad->use_cal : ad->use_card, FALSE);
	gtk_box_pack_start(GTK_BOX(uses), label("Use for:", TRUE), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(uses), ad->use_cal, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(uses), ad->use_card, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(form), uses, FALSE, FALSE, 0);

	ad->help = label("", FALSE);
	gtk_label_set_line_wrap(GTK_LABEL(ad->help), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(ad->help), 52);
	gtk_style_context_add_class(gtk_widget_get_style_context(ad->help), "dim-label");
	gtk_box_pack_start(GTK_BOX(form), ad->help, FALSE, FALSE, 0);
	GtkWidget *where = label(password_where(), FALSE);
	gtk_label_set_line_wrap(GTK_LABEL(where), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(where), 52);
	gtk_style_context_add_class(gtk_widget_get_style_context(where), "dim-label");
	gtk_box_pack_start(GTK_BOX(form), where, FALSE, FALSE, 0);

	GtkWidget *st = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	ad->spinner = gtk_spinner_new();
	ad->status = label("", FALSE);
	gtk_label_set_line_wrap(GTK_LABEL(ad->status), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(ad->status), 48);
	gtk_box_pack_start(GTK_BOX(st), ad->spinner, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(st), ad->status, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(form), st, FALSE, FALSE, 0);
	gtk_stack_add_named(GTK_STACK(ad->stack), form, "form");

	ad->back = gtk_dialog_add_button(GTK_DIALOG(ad->dlg), "Back", 1);
	GtkWidget *cancel = gtk_dialog_add_button(GTK_DIALOG(ad->dlg), "Cancel", GTK_RESPONSE_CANCEL);
	ad->ok = gtk_dialog_add_button(GTK_DIALOG(ad->dlg), "Sign In", GTK_RESPONSE_OK);
	gtk_style_context_add_class(gtk_widget_get_style_context(ad->ok), "suggested-action");
	gtk_widget_set_can_default(ad->ok, TRUE);
	gtk_window_set_default(GTK_WINDOW(ad->dlg), ad->ok);
	/* Sign In and Back do their own work; Cancel (or closing it) closes it. */
	(void)cancel;
	g_signal_connect(ad->ok, "clicked", G_CALLBACK(on_sign_in), ad);
	g_signal_connect(ad->back, "clicked", G_CALLBACK(on_back), ad);
	g_signal_connect(ad->dlg, "response", G_CALLBACK(on_response), ad);

	gtk_widget_show_all(area);
	gtk_widget_show_all(ad->dlg);
	gtk_widget_hide(ad->spinner);
	gtk_widget_hide(ad->back);
	gtk_widget_hide(ad->ok);
	gtk_stack_set_visible_child_name(GTK_STACK(ad->stack), "providers");
	gtk_window_present(GTK_WINDOW(ad->dlg));
}

/* ---- The pane ---- */

typedef struct {
	GtkWidget *box, *list, *detail, *minus, *empty;
	GtkWidget *name, *user, *caldav, *carddav, *use_cal, *use_card, *refresh, *provider;
	DavKind kind;
	ChangedFn changed;
	gpointer user_data;
	char *current;                  /* the account shown */
	gboolean filling;
	guint save_id;
} Pane;

static const int refresh_minutes[] = {5, 15, 30, 60, 0};
static const char *const refresh_words[] = {"Every 5 minutes", "Every 15 minutes", "Every 30 minutes",
					    "Every hour", "Only when I ask"};

static void pane_fill(Pane *p);

static void pane_free(gpointer data)
{
	Pane *p = data;
	if (p->save_id)
		g_source_remove(p->save_id);
	g_free(p->current);
	g_free(p);
}

/* Save what the pane shows for the current account. */
static gboolean pane_save(gpointer data)
{
	Pane *p = data;
	p->save_id = 0;
	if (!p->current)
		return G_SOURCE_REMOVE;
	g_autoptr(GPtrArray) list = accounts_load();
	Account *a = account_find(list, p->current);
	if (!a)
		return G_SOURCE_REMOVE;
	gboolean was_cal = a->calendars, was_card = a->contacts;
	g_free(a->name);
	a->name = g_strdup(gtk_entry_get_text(GTK_ENTRY(p->name)));
	if (!*a->name) {
		g_free(a->name);
		a->name = g_strdup(provider_name(a->provider));
	}
	g_free(a->user);
	a->user = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(p->user))));
	g_free(a->caldav);
	a->caldav = tidy_url(gtk_entry_get_text(GTK_ENTRY(p->caldav)));
	g_free(a->carddav);
	a->carddav = tidy_url(gtk_entry_get_text(GTK_ENTRY(p->carddav)));
	a->calendars = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->use_cal));
	a->contacts = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p->use_card));
	int r = gtk_combo_box_get_active(GTK_COMBO_BOX(p->refresh));
	if (r >= 0)
		a->refresh = refresh_minutes[r];
	GError *err = NULL;
	if (!accounts_save(list, &err)) {
		g_printerr("accounts: %s\n", err->message);
		g_error_free(err);
		return G_SOURCE_REMOVE;
	}
	/* Turned off: its folders leave this computer (the server keeps them). */
	if (was_cal && !a->calendars) {
		g_autofree char *root = vdir_root(DAV_CALDAV);
		vdir_forget_account(root, a->id);
	}
	if (was_card && !a->contacts) {
		g_autofree char *root = vdir_root(DAV_CARDDAV);
		vdir_forget_account(root, a->id);
	}
	/* The list's own row. */
	GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(p->list));
	if (row) {
		GtkWidget *l = g_object_get_data(G_OBJECT(row), "title");
		if (l)
			gtk_label_set_text(GTK_LABEL(l), a->name);
	}
	if (p->changed)
		p->changed(a->id, p->user_data);
	return G_SOURCE_REMOVE;
}

static void pane_edited(GtkWidget *w, Pane *p)
{
	(void)w;
	if (p->filling)
		return;
	if (p->save_id)
		g_source_remove(p->save_id);
	p->save_id = g_timeout_add(700, pane_save, p);
}

static void pane_show(Pane *p, const char *id)
{
	if (p->save_id) {
		g_source_remove(p->save_id);
		pane_save(p);
	}
	g_free(p->current);
	p->current = g_strdup(id);
	g_autoptr(GPtrArray) list = accounts_load();
	Account *a = account_find(list, id);
	gtk_widget_set_visible(p->detail, a != NULL);
	gtk_widget_set_sensitive(p->minus, a != NULL);
	if (!a)
		return;
	p->filling = TRUE;
	gtk_label_set_text(GTK_LABEL(p->provider), provider_name(a->provider));
	gtk_entry_set_text(GTK_ENTRY(p->name), a->name);
	gtk_entry_set_text(GTK_ENTRY(p->user), a->user);
	gtk_entry_set_text(GTK_ENTRY(p->caldav), a->caldav);
	gtk_entry_set_text(GTK_ENTRY(p->carddav), a->carddav);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(p->use_cal), a->calendars);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(p->use_card), a->contacts);
	int r = 1;
	for (int i = 0; i < (int)G_N_ELEMENTS(refresh_minutes); i++)
		if (refresh_minutes[i] == a->refresh)
			r = i;
	gtk_combo_box_set_active(GTK_COMBO_BOX(p->refresh), r);
	p->filling = FALSE;
}

static void on_row(GtkListBox *lb, GtkListBoxRow *row, Pane *p)
{
	(void)lb;
	pane_show(p, row ? g_object_get_data(G_OBJECT(row), "id") : NULL);
}

static void pane_added(const char *id, gpointer user)
{
	Pane *p = user;
	g_free(p->current);
	p->current = g_strdup(id);
	pane_fill(p);
	if (p->changed)
		p->changed(id, p->user_data);
}

static void on_plus(GtkButton *b, Pane *p)
{
	accounts_add_dialog(GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(b))), p->kind, pane_added, p);
}

static void on_minus(GtkButton *b, Pane *p)
{
	if (!p->current)
		return;
	g_autoptr(GPtrArray) list = accounts_load();
	Account *a = account_find(list, p->current);
	if (!a)
		return;
	GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(b))), GTK_DIALOG_MODAL,
					      GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Remove “%s” from this computer?", a->name);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m),
		"Its calendars and contacts leave Calendar and Contacts here. They stay on the server, "
		"and on your other devices.");
	gtk_dialog_add_button(GTK_DIALOG(m), "Cancel", GTK_RESPONSE_CANCEL);
	gtk_dialog_add_button(GTK_DIALOG(m), "Remove", GTK_RESPONSE_ACCEPT);
	int r = gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
	if (r != GTK_RESPONSE_ACCEPT)
		return;
	g_autofree char *id = g_strdup(a->id);
	g_ptr_array_remove(list, a);
	accounts_save(list, NULL);
	password_forget(id);
	g_autofree char *cr = vdir_root(DAV_CALDAV), *ar = vdir_root(DAV_CARDDAV);
	vdir_forget_account(cr, id);
	vdir_forget_account(ar, id);
	g_clear_pointer(&p->current, g_free);
	pane_fill(p);
	if (p->changed)
		p->changed(id, p->user_data);
}

static void password_typed(GtkEntry *e, GtkDialog *d)
{
	(void)e;
	gtk_dialog_response(d, GTK_RESPONSE_OK);
}

static void on_password(GtkButton *b, Pane *p)
{
	if (!p->current)
		return;
	GtkWidget *d = gtk_dialog_new_with_buttons("Change Password", GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(b))),
						   GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "Save", GTK_RESPONSE_OK, NULL);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 14);
	gtk_box_set_spacing(GTK_BOX(area), 8);
	gtk_box_pack_start(GTK_BOX(area), label("The account's new app password:", FALSE), FALSE, FALSE, 0);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(e), GTK_INPUT_PURPOSE_PASSWORD);
	g_signal_connect(e, "activate", G_CALLBACK(password_typed), d);
	gtk_box_pack_start(GTK_BOX(area), e, FALSE, FALSE, 0);
	gtk_widget_show_all(area);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK && *gtk_entry_get_text(GTK_ENTRY(e))) {
		GError *err = NULL;
		if (!password_set(p->current, gtk_entry_get_text(GTK_ENTRY(e)), &err)) {
			g_printerr("accounts: %s\n", err->message);
			g_error_free(err);
		} else if (p->changed) {
			p->changed(p->current, p->user_data);
		}
	}
	gtk_widget_destroy(d);
}

static void pane_fill(Pane *p)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(p->list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_autoptr(GPtrArray) list = accounts_load();
	GtkListBoxRow *select = NULL;
	for (guint i = 0; i < list->len; i++) {
		Account *a = list->pdata[i];
		GtkWidget *row = gtk_list_box_row_new();
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
		gtk_container_set_border_width(GTK_CONTAINER(box), 6);
		GtkWidget *t = label(a->name, FALSE);
		gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_END);
		GtkWidget *s = label(*a->user ? a->user : provider_name(a->provider), FALSE);
		gtk_label_set_ellipsize(GTK_LABEL(s), PANGO_ELLIPSIZE_END);
		gtk_style_context_add_class(gtk_widget_get_style_context(s), "dim-label");
		gtk_box_pack_start(GTK_BOX(box), t, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), s, FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(row), box);
		g_object_set_data_full(G_OBJECT(row), "id", g_strdup(a->id), g_free);
		g_object_set_data(G_OBJECT(row), "title", t);
		gtk_widget_show_all(row);
		gtk_container_add(GTK_CONTAINER(p->list), row);
		if (!select || (p->current && !strcmp(p->current, a->id)))
			select = GTK_LIST_BOX_ROW(row);
	}
	gtk_widget_set_visible(p->empty, list->len == 0);
	if (select)
		gtk_list_box_select_row(GTK_LIST_BOX(p->list), select);
	else
		pane_show(p, NULL);
}

static GtkWidget *row_entry(GtkWidget *grid, int y, const char *text, GtkWidget *w, Pane *p)
{
	gtk_grid_attach(GTK_GRID(grid), label(text, TRUE), 0, y, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), w, 1, y, 1, 1);
	gtk_widget_set_hexpand(w, TRUE);
	if (GTK_IS_ENTRY(w))
		g_signal_connect(w, "changed", G_CALLBACK(pane_edited), p);
	return w;
}

GtkWidget *accounts_pane_new(DavKind kind, ChangedFn changed, gpointer user)
{
	Pane *p = g_new0(Pane, 1);
	p->kind = kind;
	p->changed = changed;
	p->user_data = user;
	p->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	g_object_set_data_full(G_OBJECT(p->box), "pane", p, pane_free);
	gtk_container_set_border_width(GTK_CONTAINER(p->box), 16);

	GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *frame = gtk_frame_new(NULL);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(sw, 190, 230);
	p->list = gtk_list_box_new();
	g_signal_connect(p->list, "row-selected", G_CALLBACK(on_row), p);
	gtk_container_add(GTK_CONTAINER(sw), p->list);
	GtkWidget *overlay = gtk_overlay_new();
	gtk_container_add(GTK_CONTAINER(overlay), sw);
	p->empty = label("No accounts yet.\nClick + to add one.", FALSE);
	gtk_label_set_justify(GTK_LABEL(p->empty), GTK_JUSTIFY_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(p->empty), "dim-label");
	gtk_widget_set_halign(p->empty, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(p->empty, GTK_ALIGN_CENTER);
	gtk_widget_set_no_show_all(p->empty, TRUE);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), p->empty);
	gtk_container_add(GTK_CONTAINER(frame), overlay);
	gtk_box_pack_start(GTK_BOX(left), frame, TRUE, TRUE, 0);
	GtkWidget *bb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(bb), "linked");
	GtkWidget *plus = gtk_button_new_with_label("+");
	p->minus = gtk_button_new_with_label("−");
	gtk_widget_set_tooltip_text(plus, "Add an account");
	gtk_widget_set_tooltip_text(p->minus, "Remove this account");
	g_signal_connect(plus, "clicked", G_CALLBACK(on_plus), p);
	g_signal_connect(p->minus, "clicked", G_CALLBACK(on_minus), p);
	gtk_box_pack_start(GTK_BOX(bb), plus, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bb), p->minus, FALSE, FALSE, 0);
	gtk_widget_set_margin_top(bb, 6);
	gtk_box_pack_start(GTK_BOX(left), bb, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->box), left, FALSE, FALSE, 0);

	p->detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_set_no_show_all(p->detail, TRUE);
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
	p->provider = label("", FALSE);
	gtk_grid_attach(GTK_GRID(grid), label("Kind:", TRUE), 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), p->provider, 1, 0, 1, 1);
	p->name = row_entry(grid, 1, "Description:", gtk_entry_new(), p);
	p->user = row_entry(grid, 2, "User name:", gtk_entry_new(), p);
	p->caldav = row_entry(grid, 3, "Calendar server:", gtk_entry_new(), p);
	p->carddav = row_entry(grid, 4, "Contacts server:", gtk_entry_new(), p);
	GtkWidget *uses = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	p->use_cal = gtk_check_button_new_with_label("Calendars");
	p->use_card = gtk_check_button_new_with_label("Contacts");
	g_signal_connect(p->use_cal, "toggled", G_CALLBACK(pane_edited), p);
	g_signal_connect(p->use_card, "toggled", G_CALLBACK(pane_edited), p);
	gtk_box_pack_start(GTK_BOX(uses), p->use_cal, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(uses), p->use_card, FALSE, FALSE, 0);
	gtk_grid_attach(GTK_GRID(grid), label("Use for:", TRUE), 0, 5, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), uses, 1, 5, 1, 1);
	p->refresh = gtk_combo_box_text_new();
	for (guint i = 0; i < G_N_ELEMENTS(refresh_words); i++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(p->refresh), refresh_words[i]);
	g_signal_connect(p->refresh, "changed", G_CALLBACK(pane_edited), p);
	gtk_widget_set_halign(p->refresh, GTK_ALIGN_START);
	gtk_grid_attach(GTK_GRID(grid), label("Refresh:", TRUE), 0, 6, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), p->refresh, 1, 6, 1, 1);
	GtkWidget *pw = gtk_button_new_with_label("Change Password…");
	gtk_widget_set_halign(pw, GTK_ALIGN_START);
	g_signal_connect(pw, "clicked", G_CALLBACK(on_password), p);
	gtk_grid_attach(GTK_GRID(grid), label("Password:", TRUE), 0, 7, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), pw, 1, 7, 1, 1);
	gtk_box_pack_start(GTK_BOX(p->detail), grid, FALSE, FALSE, 0);
	GtkWidget *where = label(password_where(), FALSE);
	gtk_label_set_line_wrap(GTK_LABEL(where), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(where), 46);
	gtk_style_context_add_class(gtk_widget_get_style_context(where), "dim-label");
	gtk_box_pack_start(GTK_BOX(p->detail), where, FALSE, FALSE, 0);
	gtk_widget_show_all(grid);
	gtk_widget_show(where);
	gtk_box_pack_start(GTK_BOX(p->box), p->detail, TRUE, TRUE, 0);

	pane_fill(p);
	gtk_widget_show_all(p->box);
	return p->box;
}
