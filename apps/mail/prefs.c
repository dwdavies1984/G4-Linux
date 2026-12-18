/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Preferences, as Mail's in Mac OS X 10.15 (a row of pictures along the top: General,
 * Accounts, Viewing, Composing, Signatures), and the sheets: adding an account, a
 * certificate Mail can't verify, a password the server refused, an account's
 * connection.
 *
 * The certificate sheet never lets a bad certificate through by default: Cancel is
 * the default, and Connect only works once you've shown the certificate and ticked
 * "Always trust" for that server; that exact certificate is then trusted there, and
 * nothing else. */
#include "mail.h"

static void add_class(GtkWidget *w, const char *c)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), c);
}

static GtkWidget *caption(const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	add_class(l, "caption");
	return l;
}

static GtkWidget *note(const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 56);
	add_class(l, "note");
	return l;
}

static GtkWidget *form(void)
{
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 9);
	gtk_grid_set_column_spacing(GTK_GRID(g), 10);
	add_class(g, "form");
	return g;
}

static void form_row(GtkWidget *g, int row, const char *label, GtkWidget *w)
{
	if (label)
		gtk_grid_attach(GTK_GRID(g), caption(label), 0, row, 1, 1);
	gtk_widget_set_halign(w, GTK_ALIGN_START);
	gtk_grid_attach(GTK_GRID(g), w, 1, row, 1, 1);
}

static GtkWidget *combo(const char *const *ids, const char *const *labels, int n, const char *current)
{
	GtkWidget *c = gtk_combo_box_text_new();
	for (int i = 0; i < n; i++)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), ids[i], labels[i]);
	if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), current))
		gtk_combo_box_set_active(GTK_COMBO_BOX(c), 0);
	return c;
}

/* ======================================================================== */
/* Preferences                                                              */
/* ======================================================================== */

static GtkWidget *prefs_win, *prefs_stack;
static GtkWidget *tab_btn[5];
static const char *TABS[] = {"General", "Accounts", "Viewing", "Composing", "Signatures"};
static const IconId TAB_ICONS[] = {IC_GENERAL, IC_ACCOUNTS, IC_VIEWING, IC_COMPOSING, IC_SIGNATURE};

static void on_combo_setting(GtkComboBox *c, gpointer key)
{
	const char *id = gtk_combo_box_get_active_id(c);
	if (!id)
		return;
	if (!strcmp(key, "check-minutes") || !strcmp(key, "preview-lines"))
		set_setting_int(key, atoi(id));
	else
		set_setting_str(key, id);
	if (!strcmp(key, "preview-lines")) {
		window_refresh_list();
	} else if (!strcmp(key, "badge")) {
		window_update_counts();
	}
}

static void on_check_setting(GtkToggleButton *b, gpointer key)
{
	gboolean on = gtk_toggle_button_get_active(b);
	if (!strcmp(key, "prefer-plain-inverse"))
		set_setting_bool("prefer-plain", !on);
	else
		set_setting_bool(key, on);
	if (!strcmp(key, "conversations") || !strcmp(key, "prefer-plain-inverse") || !strcmp(key, "load-remote"))
		window_refresh_list();
}

static GtkWidget *check(const char *label, const char *key, gboolean value)
{
	GtkWidget *c = gtk_check_button_new_with_label(label);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(c), value);
	g_signal_connect(c, "toggled", G_CALLBACK(on_check_setting), (gpointer)key);
	return c;
}

static void on_downloads(GtkFileChooserButton *b, gpointer u)
{
	(void)u;
	char *p = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(b));
	if (p)
		set_setting_str("downloads", p);
	g_free(p);
}

static GtkWidget *page_general(void)
{
	GtkWidget *g = form();
	char *v;
	static const char *const cid[] = {"5", "15", "30", "60"};
	static const char *const cl[] = {"Automatically", "Every 15 minutes", "Every 30 minutes", "Every hour"};
	v = g_strdup_printf("%d", setting_int("check-minutes", 5));
	GtkWidget *c = combo(cid, cl, 4, v);
	g_free(v);
	g_signal_connect(c, "changed", G_CALLBACK(on_combo_setting), (gpointer)"check-minutes");
	form_row(g, 0, "Check for new messages:", c);
	GtkWidget *cn = note("Automatically: new mail appears as it arrives, on servers that offer IDLE (most do); "
			     "on others, every five minutes.");
	gtk_grid_attach(GTK_GRID(g), cn, 1, 1, 1, 1);
	static const char *const nid[] = {"inbox", "none"};
	static const char *const nl[] = {"Inbox Only", "None"};
	v = setting_str("notifications", "inbox");
	c = combo(nid, nl, 2, v);
	g_free(v);
	g_signal_connect(c, "changed", G_CALLBACK(on_combo_setting), (gpointer)"notifications");
	form_row(g, 2, "New message notifications:", c);
	v = setting_str("badge", "inbox");
	c = combo(nid, nl, 2, v);
	g_free(v);
	g_signal_connect(c, "changed", G_CALLBACK(on_combo_setting), (gpointer)"badge");
	form_row(g, 3, "Dock unread count:", c);
	GtkWidget *dl = gtk_file_chooser_button_new("Downloads Folder", GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER);
	const char *def = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
	v = setting_str("downloads", def ? def : g_get_home_dir());
	gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(dl), v);
	g_free(v);
	g_signal_connect(dl, "file-set", G_CALLBACK(on_downloads), NULL);
	gtk_widget_set_size_request(dl, 220, -1);
	form_row(g, 4, "Downloads folder:", dl);
	GtkWidget *look = note("Light or Dark, and the accent colour: System Settings, General.");
	gtk_grid_attach(GTK_GRID(g), look, 1, 5, 1, 1);
	GtkWidget *pw = note(secret_where());
	gtk_widget_set_margin_top(pw, 12);
	gtk_grid_attach(GTK_GRID(g), pw, 0, 6, 2, 1);
	return g;
}

static GtkWidget *page_viewing(void)
{
	GtkWidget *g = form();
	static const char *const pid[] = {"0", "1", "2"};
	static const char *const pl[] = {"None", "1 line", "2 lines"};
	char *v = g_strdup_printf("%d", setting_int("preview-lines", 2));
	GtkWidget *c = combo(pid, pl, 3, v);
	g_free(v);
	g_signal_connect(c, "changed", G_CALLBACK(on_combo_setting), (gpointer)"preview-lines");
	form_row(g, 0, "List preview:", c);
	form_row(g, 1, NULL, check("Organise by conversation", "conversations", setting_bool("conversations", TRUE)));
	form_row(g, 2, NULL, check("Show messages in HTML when they have it", "prefer-plain-inverse", !setting_bool("prefer-plain", FALSE)));
	form_row(g, 3, NULL, check("Load remote content in messages", "load-remote", setting_bool("load-remote", FALSE)));
	gtk_grid_attach(GTK_GRID(g),
			note("Remote content is pictures and styles a message fetches from the internet when it’s read. Left off, "
			     "senders can’t tell when (or where) you read their messages; each message has a button to load it."),
			1, 4, 1, 1);
	gtk_grid_attach(GTK_GRID(g),
			note("HTML messages are shown with JavaScript turned off and links opening in the browser."), 1, 5, 1, 1);
	return g;
}

static void on_default_account(GtkComboBox *c, gpointer u)
{
	(void)u;
	const char *id = gtk_combo_box_get_active_id(c);
	if (id)
		set_setting_str("default-account", id);
}

static GtkWidget *page_composing(void)
{
	GtkWidget *g = form();
	GtkWidget *c = gtk_combo_box_text_new();
	for (guint i = 0; i < accounts->len; i++) {
		Account *a = accounts->pdata[i];
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), a->id, a->email);
	}
	char *v = setting_str("default-account", "");
	if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), v))
		gtk_combo_box_set_active(GTK_COMBO_BOX(c), 0);
	g_free(v);
	g_signal_connect(c, "changed", G_CALLBACK(on_default_account), NULL);
	form_row(g, 0, "Send new messages from:", c);
	form_row(g, 1, "Message format:", gtk_label_new("Plain Text"));
	form_row(g, 2, NULL, check("Quote the text of the original message when replying", "quote", setting_bool("quote", TRUE)));
	gtk_grid_attach(GTK_GRID(g),
			note("Drafts are saved to each account’s Drafts mailbox on its server while you write. A copy of each "
			     "message sent goes to its Sent mailbox, unless the provider keeps its own (Google, Outlook)."),
			1, 3, 1, 1);
	return g;
}

/* ---- Accounts ---- */

typedef struct {
	GtkWidget *list, *detail;
	GtkWidget *enabled, *desc, *email, *name, *ihost, *iport, *isec, *iuser, *ohost, *oport, *osec, *ouser, *saves, *conn;
	Account *a;
} AccountsPage;

static AccountsPage ap;

static GtkWidget *entry_with(const char *text, int width)
{
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e), text ? text : "");
	gtk_widget_set_size_request(e, width, -1);
	return e;
}

static GtkWidget *sec_combo(Security s)
{
	static const char *const ids[] = {"tls", "starttls"};
	static const char *const ls[] = {"TLS (SSL)", "STARTTLS"};
	return combo(ids, ls, 2, s == SEC_STARTTLS ? "starttls" : "tls");
}

static void on_account_save(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	Account *a = ap.a;
	if (!a)
		return;
#define T(e) g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(e))))
	g_free(a->desc), a->desc = T(ap.desc);
	g_free(a->email), a->email = T(ap.email);
	g_free(a->name), a->name = T(ap.name);
	g_free(a->imap_host), a->imap_host = T(ap.ihost);
	g_free(a->imap_user), a->imap_user = T(ap.iuser);
	g_free(a->smtp_host), a->smtp_host = T(ap.ohost);
	g_free(a->smtp_user), a->smtp_user = T(ap.ouser);
#undef T
	a->imap_port = atoi(gtk_entry_get_text(GTK_ENTRY(ap.iport)));
	a->smtp_port = atoi(gtk_entry_get_text(GTK_ENTRY(ap.oport)));
	a->imap_sec = !g_strcmp0(gtk_combo_box_get_active_id(GTK_COMBO_BOX(ap.isec)), "starttls") ? SEC_STARTTLS : SEC_TLS;
	a->smtp_sec = !g_strcmp0(gtk_combo_box_get_active_id(GTK_COMBO_BOX(ap.osec)), "starttls") ? SEC_STARTTLS : SEC_TLS;
	a->server_saves_sent = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ap.saves));
	gboolean was = a->enabled;
	a->enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ap.enabled));
	if (!*a->desc) {
		g_free(a->desc);
		a->desc = g_strdup(a->email);
	}
	accounts_save();
	if (a->enabled)
		sync_restart(a);
	else if (was)
		sync_stop(a);
	window_accounts_changed();
}

static void on_change_password(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	if (ap.a)
		password_sheet(GTK_WINDOW(prefs_win), ap.a, NULL);
}

static void show_account(Account *a)
{
	ap.a = a;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(ap.detail));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	if (!a) {
		gtk_box_pack_start(GTK_BOX(ap.detail), note("No accounts yet: add one with +."), FALSE, FALSE, 20);
		gtk_widget_show_all(ap.detail);
		return;
	}
	GtkWidget *g = form();
	int r = 0;
	ap.enabled = gtk_check_button_new_with_label("Enable this account");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ap.enabled), a->enabled);
	form_row(g, r++, NULL, ap.enabled);
	form_row(g, r++, "Description:", ap.desc = entry_with(a->desc, 240));
	form_row(g, r++, "Email Address:", ap.email = entry_with(a->email, 240));
	form_row(g, r++, "Full Name:", ap.name = entry_with(a->name, 240));
	GtkWidget *h = gtk_label_new("Incoming Mail Server (IMAP)");
	add_class(h, "big");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_grid_attach(GTK_GRID(g), h, 0, r++, 2, 1);
	form_row(g, r++, "Host Name:", ap.ihost = entry_with(a->imap_host, 240));
	char port[16];
	g_snprintf(port, sizeof port, "%d", a->imap_port);
	GtkWidget *pb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_box_pack_start(GTK_BOX(pb), ap.iport = entry_with(port, 60), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pb), ap.isec = sec_combo(a->imap_sec), FALSE, FALSE, 0);
	form_row(g, r++, "Port:", pb);
	form_row(g, r++, "User Name:", ap.iuser = entry_with(a->imap_user, 240));
	h = gtk_label_new("Outgoing Mail Server (SMTP)");
	add_class(h, "big");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_grid_attach(GTK_GRID(g), h, 0, r++, 2, 1);
	form_row(g, r++, "Host Name:", ap.ohost = entry_with(a->smtp_host, 240));
	g_snprintf(port, sizeof port, "%d", a->smtp_port);
	pb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_box_pack_start(GTK_BOX(pb), ap.oport = entry_with(port, 60), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pb), ap.osec = sec_combo(a->smtp_sec), FALSE, FALSE, 0);
	form_row(g, r++, "Port:", pb);
	form_row(g, r++, "User Name:", ap.ouser = entry_with(a->smtp_user, 240));
	ap.saves = gtk_check_button_new_with_label("The provider keeps its own copy of messages sent");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ap.saves), a->server_saves_sent);
	form_row(g, r++, NULL, ap.saves);
	GtkWidget *pw = gtk_button_new_with_label(a->oauth ? "Sign In Again…" : "Change Password…");
	g_signal_connect(pw, "clicked", G_CALLBACK(on_change_password), NULL);
	if (a->oauth) {
		char *t = g_strdup_printf("Signed in with %s", oauth_name(oauth_service_for(a)));
		form_row(g, r++, "Sign-In:", note(t));
		g_free(t);
		form_row(g, r++, NULL, pw);
	} else {
		form_row(g, r++, "Password:", pw);
	}
	char *c = a->tls_summary ? g_strdup_printf("Connected securely: %s", a->tls_summary)
				 : g_strdup(a->status ? a->status : "Not connected yet.");
	ap.conn = note(c);
	g_free(c);
	form_row(g, r++, "Connection:", ap.conn);
	gtk_grid_attach(GTK_GRID(g), note("Mail only connects with TLS: there's no unencrypted choice."), 1, r++, 1, 1);
	GtkWidget *save = gtk_button_new_with_label("Save");
	gtk_widget_set_halign(save, GTK_ALIGN_END);
	g_signal_connect(save, "clicked", G_CALLBACK(on_account_save), NULL);
	gtk_grid_attach(GTK_GRID(g), save, 1, r++, 1, 1);
	GtkWidget *sc = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(sc), g);
	gtk_box_pack_start(GTK_BOX(ap.detail), sc, TRUE, TRUE, 0);
	gtk_widget_show_all(ap.detail);
}

static void fill_account_list(void)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(ap.list));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	for (guint i = 0; i < accounts->len; i++) {
		Account *a = accounts->pdata[i];
		GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
		GtkWidget *n = gtk_label_new(a->desc);
		gtk_label_set_xalign(GTK_LABEL(n), 0);
		gtk_label_set_ellipsize(GTK_LABEL(n), PANGO_ELLIPSIZE_END);
		GtkWidget *e = note(a->enabled ? "IMAP" : "Off");
		gtk_box_pack_start(GTK_BOX(b), n, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(b), e, FALSE, FALSE, 0);
		gtk_list_box_insert(GTK_LIST_BOX(ap.list), b, -1);
	}
	gtk_widget_show_all(ap.list);
	GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(ap.list), 0);
	if (first)
		gtk_list_box_select_row(GTK_LIST_BOX(ap.list), first);
	else
		show_account(NULL);
}

static void on_account_row(GtkListBox *l, GtkListBoxRow *r, gpointer u)
{
	(void)l;
	(void)u;
	if (!r)
		return;
	int i = gtk_list_box_row_get_index(r);
	if (i >= 0 && (guint)i < accounts->len)
		show_account(accounts->pdata[i]);
}

static void on_add_account(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	setup_account_sheet(GTK_WINDOW(prefs_win));
}

static void on_remove_account(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	Account *a = ap.a;
	if (!a)
		return;
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(prefs_win), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
					      "Remove the account “%s”?", a->desc);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
						 "Its mail stays on the server; Mail forgets its copy here, its settings and its password.");
	gtk_dialog_add_buttons(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL, "Remove", GTK_RESPONSE_OK, NULL);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	if (r != GTK_RESPONSE_OK)
		return;
	char *id = g_strdup(a->id);
	account_remove(a);
	ap.a = NULL;
	store_forget_account(ui_db, id);
	g_free(id);
	fill_account_list();
	window_accounts_changed();
}

static GtkWidget *page_accounts(void)
{
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_set_border_width(GTK_CONTAINER(left), 12);
	ap.list = gtk_list_box_new();
	g_signal_connect(ap.list, "row-selected", G_CALLBACK(on_account_row), NULL);
	GtkWidget *ls = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(ls), GTK_SHADOW_IN);
	gtk_widget_set_size_request(ls, 170, -1);
	gtk_container_add(GTK_CONTAINER(ls), ap.list);
	gtk_box_pack_start(GTK_BOX(left), ls, TRUE, TRUE, 0);
	GtkWidget *pm = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(pm), "linked");
	GtkWidget *plus = gtk_button_new_with_label("+"), *minus = gtk_button_new_with_label("−");
	gtk_widget_set_tooltip_text(plus, "Add an account");
	gtk_widget_set_tooltip_text(minus, "Remove this account");
	g_signal_connect(plus, "clicked", G_CALLBACK(on_add_account), NULL);
	g_signal_connect(minus, "clicked", G_CALLBACK(on_remove_account), NULL);
	gtk_box_pack_start(GTK_BOX(pm), plus, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pm), minus, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(left), pm, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(h), left, FALSE, FALSE, 0);
	ap.detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(h), ap.detail, TRUE, TRUE, 0);
	fill_account_list();
	return h;
}

/* ---- Signatures ---- */

static GtkWidget *sig_list, *sig_text;
static Account *sig_account;

static void save_signature(void)
{
	if (!sig_account)
		return;
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(sig_text));
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(b, &s, &e);
	char *t = gtk_text_buffer_get_text(b, &s, &e, FALSE);
	if (g_strcmp0(t, sig_account->signature ? sig_account->signature : "")) {
		g_free(sig_account->signature);
		sig_account->signature = t;
		accounts_save();
	} else {
		g_free(t);
	}
}

static void on_sig_row(GtkListBox *l, GtkListBoxRow *r, gpointer u)
{
	(void)l;
	(void)u;
	save_signature();
	int i = r ? gtk_list_box_row_get_index(r) : -1;
	sig_account = i >= 0 && (guint)i < accounts->len ? accounts->pdata[i] : NULL;
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(sig_text));
	gtk_text_buffer_set_text(b, sig_account && sig_account->signature ? sig_account->signature : "", -1);
	gtk_widget_set_sensitive(sig_text, sig_account != NULL);
}

static gboolean on_sig_focus_out(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w;
	(void)e;
	(void)u;
	save_signature();
	return FALSE;
}

static GtkWidget *page_signatures(void)
{
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_container_set_border_width(GTK_CONTAINER(h), 12);
	sig_list = gtk_list_box_new();
	for (guint i = 0; i < accounts->len; i++) {
		Account *a = accounts->pdata[i];
		GtkWidget *l = gtk_label_new(a->desc);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_list_box_insert(GTK_LIST_BOX(sig_list), l, -1);
	}
	GtkWidget *ls = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(ls), GTK_SHADOW_IN);
	gtk_widget_set_size_request(ls, 170, -1);
	gtk_container_add(GTK_CONTAINER(ls), sig_list);
	gtk_box_pack_start(GTK_BOX(h), ls, FALSE, FALSE, 0);
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	sig_text = gtk_text_view_new();
	add_class(sig_text, "compose");
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(sig_text), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(sig_text), 8);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(sig_text), 6);
	g_signal_connect(sig_text, "focus-out-event", G_CALLBACK(on_sig_focus_out), NULL);
	GtkWidget *ts = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(ts), GTK_SHADOW_IN);
	gtk_container_add(GTK_CONTAINER(ts), sig_text);
	gtk_box_pack_start(GTK_BOX(right), ts, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(right), note("Added to new messages, replies and forwards from this account, after a “-- ” line."),
			   FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(h), right, TRUE, TRUE, 0);
	g_signal_connect(sig_list, "row-selected", G_CALLBACK(on_sig_row), NULL);
	GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(sig_list), 0);
	if (first)
		gtk_list_box_select_row(GTK_LIST_BOX(sig_list), first);
	else
		gtk_widget_set_sensitive(sig_text, FALSE);
	return h;
}

static void on_tab(GtkToggleButton *b, gpointer u)
{
	int i = GPOINTER_TO_INT(u);
	if (!gtk_toggle_button_get_active(b)) {
		gboolean any = FALSE;
		for (int k = 0; k < 5; k++)
			any |= gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(tab_btn[k]));
		if (!any)
			gtk_toggle_button_set_active(b, TRUE);
		return;
	}
	for (int k = 0; k < 5; k++)
		if (k != i)
			gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tab_btn[k]), FALSE);
	gtk_stack_set_visible_child_name(GTK_STACK(prefs_stack), TABS[i]);
	gtk_window_set_title(GTK_WINDOW(prefs_win), TABS[i]);
}

static void on_prefs_destroy(GtkWidget *w, gpointer u)
{
	(void)w;
	(void)u;
	save_signature();
	sig_account = NULL;
	prefs_win = NULL;
	memset(&ap, 0, sizeof ap);
}

static gboolean on_prefs_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)u;
	guint mods = e->state & gtk_accelerator_get_default_mod_mask();
	if (e->keyval == GDK_KEY_Escape || (mods == GDK_CONTROL_MASK && (e->keyval == GDK_KEY_w || e->keyval == GDK_KEY_comma))) {
		gtk_widget_destroy(w);
		return TRUE;
	}
	return FALSE;
}

void prefs_show(int page)
{
	if (prefs_win) {
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tab_btn[CLAMP(page, 0, 4)]), TRUE);
		gtk_window_present(GTK_WINDOW(prefs_win));
		return;
	}
	prefs_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_application(GTK_WINDOW(prefs_win), app);
	add_class(prefs_win, "g4mail-aux");
	gtk_window_set_default_size(GTK_WINDOW(prefs_win), 640, 500);
	gtk_window_set_resizable(GTK_WINDOW(prefs_win), TRUE);
	if (main_window)
		gtk_window_set_transient_for(GTK_WINDOW(prefs_win), main_window);
	g_signal_connect(prefs_win, "destroy", G_CALLBACK(on_prefs_destroy), NULL);
	g_signal_connect(prefs_win, "key-press-event", G_CALLBACK(on_prefs_key), NULL);
	GtkWidget *vb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(prefs_win), vb);
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	add_class(bar, "prefbar");
	gtk_box_pack_start(GTK_BOX(vb), bar, FALSE, FALSE, 0);
	prefs_stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(prefs_stack), page_general(), TABS[0]);
	gtk_stack_add_named(GTK_STACK(prefs_stack), page_accounts(), TABS[1]);
	gtk_stack_add_named(GTK_STACK(prefs_stack), page_viewing(), TABS[2]);
	gtk_stack_add_named(GTK_STACK(prefs_stack), page_composing(), TABS[3]);
	gtk_stack_add_named(GTK_STACK(prefs_stack), page_signatures(), TABS[4]);
	gtk_box_pack_start(GTK_BOX(vb), prefs_stack, TRUE, TRUE, 0);
	for (int i = 0; i < 5; i++) {
		tab_btn[i] = gtk_toggle_button_new();
		GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		gtk_box_pack_start(GTK_BOX(b), color_icon_widget(TAB_ICONS[i], 32), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(b), gtk_label_new(TABS[i]), FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(tab_btn[i]), b);
		gtk_widget_set_can_focus(tab_btn[i], FALSE);
		g_signal_connect(tab_btn[i], "toggled", G_CALLBACK(on_tab), GINT_TO_POINTER(i));
		gtk_box_pack_start(GTK_BOX(bar), tab_btn[i], FALSE, FALSE, 0);
	}
	gtk_widget_show_all(prefs_win);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tab_btn[CLAMP(page, 0, 4)]), TRUE);
	gtk_window_set_title(GTK_WINDOW(prefs_win), TABS[CLAMP(page, 0, 4)]);
}

/* ======================================================================== */
/* The certificate sheet                                                    */
/* ======================================================================== */

static void on_trust_toggled(GtkToggleButton *b, GtkWidget *connect)
{
	gtk_widget_set_sensitive(connect, gtk_toggle_button_get_active(b));
}

static void on_show_cert(GtkButton *b, GtkWidget *details)
{
	gboolean show = !gtk_widget_get_visible(details);
	gtk_widget_set_visible(details, show);
	gtk_button_set_label(b, show ? "Hide Certificate" : "Show Certificate");
}

/* TRUE if the person chose to trust it (and it's now trusted). */
static gboolean cert_ask(GtkWindow *parent, CertInfo *c)
{
	GtkWidget *d = gtk_dialog_new();
	gtk_window_set_transient_for(GTK_WINDOW(d), parent);
	gtk_window_set_modal(GTK_WINDOW(d), TRUE);
	gtk_window_set_title(GTK_WINDOW(d), "Verify Certificate");
	add_class(d, "g4mail-aux");
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 18);
	gtk_box_set_spacing(GTK_BOX(area), 10);
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	GtkWidget *ic = icon_widget(IC_LOCK, 44);
	gtk_widget_set_valign(ic, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(top), ic, FALSE, FALSE, 0);
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	char *t = g_strdup_printf("Mail can’t verify the identity of the server “%s”.", c->host);
	GtkWidget *h = gtk_label_new(t);
	g_free(t);
	add_class(h, "big");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_label_set_line_wrap(GTK_LABEL(h), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(h), 52);
	gtk_box_pack_start(GTK_BOX(words), h, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), note(c->problem ? c->problem : ""), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words),
			   note("Someone could be pretending to be this server to read your password and your mail. Unless you know "
				"why its certificate isn’t trusted (a server at home with a certificate it made itself, say), "
				"don’t connect."),
			   FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), words, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(area), top, FALSE, FALSE, 0);

	GtkWidget *details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(g), 10);
	gtk_grid_set_row_spacing(GTK_GRID(g), 4);
	const char *keys[] = {"Issued to:", "Issued by:", "Names:", "Valid from:", "Expires:", "SHA-256:"};
	const char *vals[] = {c->subject, c->issuer, c->names, c->not_before, c->not_after, c->sha256};
	for (int i = 0; i < 6; i++) {
		GtkWidget *k = caption(keys[i]);
		gtk_label_set_yalign(GTK_LABEL(k), 0);
		GtkWidget *v = gtk_label_new(vals[i] && *vals[i] ? vals[i] : "—");
		gtk_label_set_xalign(GTK_LABEL(v), 0);
		gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
		gtk_label_set_line_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
		gtk_label_set_max_width_chars(GTK_LABEL(v), 48);
		gtk_label_set_selectable(GTK_LABEL(v), TRUE);
		if (i == 5)
			add_class(v, "mono");
		gtk_grid_attach(GTK_GRID(g), k, 0, i, 1, 1);
		gtk_grid_attach(GTK_GRID(g), v, 1, i, 1, 1);
	}
	gtk_box_pack_start(GTK_BOX(details), g, FALSE, FALSE, 0);
	char *ct = g_strdup_printf("Always trust this certificate when connecting to “%s” (port %d)", c->host, c->port);
	GtkWidget *trust = gtk_check_button_new_with_label(ct);
	g_free(ct);
	gtk_box_pack_start(GTK_BOX(details), trust, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(area), details, FALSE, FALSE, 0);

	GtkWidget *show = gtk_dialog_add_button(GTK_DIALOG(d), "Show Certificate", 1);
	gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL);
	GtkWidget *connect = gtk_dialog_add_button(GTK_DIALOG(d), "Connect", GTK_RESPONSE_ACCEPT);
	gtk_widget_set_sensitive(connect, FALSE);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
	g_signal_connect(trust, "toggled", G_CALLBACK(on_trust_toggled), connect);
	gtk_widget_show_all(details);
	gtk_widget_set_no_show_all(details, TRUE);
	gtk_widget_hide(details);
	gtk_widget_show_all(d);
	gboolean ok = FALSE;
	for (;;) {
		int r = gtk_dialog_run(GTK_DIALOG(d));
		if (r == 1) {
			on_show_cert(GTK_BUTTON(show), details);
			continue;
		}
		ok = r == GTK_RESPONSE_ACCEPT && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(trust)) && c->sha256;
		break;
	}
	gtk_widget_destroy(d);
	if (ok)
		tls_trust(c->host, c->port, c->sha256);
	return ok;
}

void cert_sheet(GtkWindow *parent, Account *a, CertInfo *c)
{
	char *id = a ? g_strdup(a->id) : NULL;
	gboolean ok = cert_ask(parent, c);
	Account *still = id ? account_by_id(id) : NULL;
	if (ok && still) {
		g_clear_pointer(&still->status, g_free);
		sync_restart(still);
	}
	window_cert_closed(id);
	window_show_status(still);
	g_free(id);
}

/* ======================================================================== */
/* Passwords and an account's connection                                    */
/* ======================================================================== */

static GHashTable *asking;   /* account ids with a password sheet up */

/* ---- App passwords: why, three steps, and the button that opens the page ---- */

static void on_open_app_page(GtkButton *b, gpointer url)
{
	open_uri(GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(b))), url);
}

static GtkWidget *app_password_panel(const AppPassword *apw)
{
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	add_class(v, "app-password");
	GtkWidget *h = gtk_label_new(apw->headline);
	add_class(h, "big");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_label_set_line_wrap(GTK_LABEL(h), TRUE);
	gtk_box_pack_start(GTK_BOX(v), h, FALSE, FALSE, 0);
	char *t = g_strdup_printf("Your normal %s password won’t work here.", apw->who);
	GtkWidget *sub = gtk_label_new(t);
	g_free(t);
	gtk_label_set_xalign(GTK_LABEL(sub), 0);
	gtk_label_set_line_wrap(GTK_LABEL(sub), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(sub), 56);
	gtk_box_pack_start(GTK_BOX(v), sub, FALSE, FALSE, 0);
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 5);
	gtk_grid_set_column_spacing(GTK_GRID(g), 6);
	gtk_widget_set_margin_top(g, 4);
	for (int i = 0; i < 3; i++) {
		char n[8];
		g_snprintf(n, sizeof n, "%d.", i + 1);
		GtkWidget *nl = note(n);
		gtk_label_set_xalign(GTK_LABEL(nl), 1);
		gtk_widget_set_valign(nl, GTK_ALIGN_START);
		gtk_grid_attach(GTK_GRID(g), nl, 0, i, 1, 1);
		GtkWidget *sl = note(apw->steps[i]);
		gtk_widget_set_hexpand(sl, TRUE);
		gtk_grid_attach(GTK_GRID(g), sl, 1, i, 1, 1);
	}
	gtk_box_pack_start(GTK_BOX(v), g, FALSE, FALSE, 0);
	GtkWidget *b = gtk_button_new_with_label(apw->button);
	gtk_widget_set_halign(b, GTK_ALIGN_START);
	gtk_widget_set_margin_top(b, 4);
	gtk_widget_set_margin_start(b, 18);
	g_signal_connect(b, "clicked", G_CALLBACK(on_open_app_page), (gpointer)apw->url);
	gtk_box_pack_start(GTK_BOX(v), b, FALSE, FALSE, 0);
	return v;
}

/* NULL if `clean` (spaces gone) could be an app password; else why not, for people. */
static char *app_password_problem(const AppPassword *apw, const char *clean)
{
	if (!*clean)
		return g_strdup("Paste the app password.");
	long n = g_utf8_strlen(clean, -1);
	if (apw->length && n != apw->length)
		return g_strdup_printf("That isn’t an app password: %s’s are %d characters long (spaces don’t count), "
				       "and that is %ld. Your normal %s password won’t work here.", apw->who, apw->length, n, apw->who);
	return NULL;
}

static void app_password_sheet(GtkWindow *parent, const char *id, const AppPassword *apw, const char *why)
{
	Account *a = account_by_id(id);
	GtkWidget *d = gtk_dialog_new_with_buttons("App Password", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_OK, NULL);
	add_class(d, "g4mail-aux");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 18);
	gtk_box_set_spacing(GTK_BOX(area), 8);
	gtk_box_pack_start(GTK_BOX(area), app_password_panel(apw), FALSE, FALSE, 0);
	GtkWidget *g = form();
	gtk_container_set_border_width(GTK_CONTAINER(g), 0);
	GtkWidget *who = gtk_label_new(a->email);
	gtk_label_set_xalign(GTK_LABEL(who), 0);
	gtk_label_set_selectable(GTK_LABEL(who), TRUE);
	form_row(g, 0, "Account:", who);
	GtkWidget *e = entry_with("", 250);
	gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(e), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	if (apw->length) {
		char *ph = g_strdup_printf("%d characters", apw->length);
		gtk_entry_set_placeholder_text(GTK_ENTRY(e), ph);
		g_free(ph);
	}
	form_row(g, 1, "App Password:", e);
	gtk_box_pack_start(GTK_BOX(area), g, FALSE, FALSE, 0);
	GtkWidget *problem = note("");
	add_class(problem, "problem");
	gtk_box_pack_start(GTK_BOX(area), problem, FALSE, FALSE, 0);
	if (why) {
		char *w = g_strdup_printf("%s said: %s", apw->who, why);
		gtk_box_pack_start(GTK_BOX(area), note(w), FALSE, FALSE, 0);
		g_free(w);
	}
	gtk_box_pack_start(GTK_BOX(area), note(secret_where()), FALSE, FALSE, 0);
	gtk_widget_show_all(d);
	gtk_widget_hide(problem);
	gtk_widget_grab_focus(e);
	for (;;) {
		int r = gtk_dialog_run(GTK_DIALOG(d));
		Account *still = account_by_id(id);
		if (r != GTK_RESPONSE_OK || !still)
			break;
		char *clean = app_password_clean(gtk_entry_get_text(GTK_ENTRY(e)));
		char *bad = app_password_problem(apw, clean);
		if (bad) {
			gtk_label_set_text(GTK_LABEL(problem), bad);
			gtk_widget_show(problem);
			g_free(bad);
			wipe_free(clean);
			continue;
		}
		GError *err = NULL;
		if (!secret_store(still->id, clean, &err)) {
			message_dialog(parent, GTK_MESSAGE_WARNING, "Mail couldn’t keep the app password.", err ? err->message : NULL);
			g_clear_error(&err);
		} else {
			g_clear_pointer(&still->status, g_free);
			sync_restart(still);
			window_show_status(still);
		}
		wipe_free(clean);
		break;
	}
	/* the entry's text, gone */
	gtk_entry_set_text(GTK_ENTRY(e), "");
	gtk_widget_destroy(d);
}

/* ---- Signing in with Google or Microsoft: the sheet while the browser has it ---- */

typedef void (*SignInDone)(const char *refresh, const char *access, int expires_in, const GError *err, gpointer user);
typedef struct {
	GtkWidget *dlg;
	OAuthFlow *flow;
	SignInDone done;
	gpointer user;
} SignIn;

static void signin_flow_done(const char *refresh, const char *access, int expires_in, const GError *err, gpointer u)
{
	SignIn *si = u;
	gtk_widget_destroy(si->dlg);
	si->done(refresh, access, expires_in, err, si->user);
	g_free(si);
}

static void on_signin_response(GtkDialog *d, int r, SignIn *si)
{
	if (r == 1) {
		/* (the browser was closed, or the tab lost) */
		GError *e = NULL;
		if (!oauth_flow_reopen(si->flow, &e)) {
			message_dialog(GTK_WINDOW(d), GTK_MESSAGE_WARNING, "Mail couldn’t open the page.", e->message);
			g_error_free(e);
		}
		return;
	}
	/* Cancel: the port closes, and whatever the browser does next goes nowhere */
	oauth_flow_cancel(si->flow);
	gtk_widget_destroy(si->dlg);
	GError *e = g_error_new_literal(MAIL_ERROR, MAIL_ERR_CANCELLED, "Cancelled.");
	si->done(NULL, NULL, 0, e, si->user);
	g_error_free(e);
	g_free(si);
}

static gboolean on_signin_delete(GtkWidget *w, GdkEvent *ev, SignIn *si)
{
	(void)ev;
	on_signin_response(GTK_DIALOG(w), GTK_RESPONSE_CANCEL, si);
	return TRUE;
}

/* Opens the provider's page in the browser and shows "Finish signing in in Browser…"
 * until it's done or cancelled; then done(), once. FALSE: it couldn't start (said). */
static gboolean signin_start(GtkWindow *parent, const char *svc, const char *email, SignInDone done, gpointer user)
{
	SignIn *si = g_new0(SignIn, 1);
	si->done = done;
	si->user = user;
	GError *e = NULL;
	si->flow = oauth_signin(svc, email, signin_flow_done, si, &e);
	if (!si->flow) {
		message_dialog(parent, GTK_MESSAGE_WARNING, "Mail couldn’t start signing in.", e ? e->message : NULL);
		g_clear_error(&e);
		g_free(si);
		return FALSE;
	}
	si->dlg = gtk_dialog_new_with_buttons("Sign In", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      "Open the Page Again", 1, "Cancel", GTK_RESPONSE_CANCEL, NULL);
	add_class(si->dlg, "g4mail-aux");
	gtk_window_set_default_size(GTK_WINDOW(si->dlg), 420, -1);
	gtk_dialog_set_default_response(GTK_DIALOG(si->dlg), GTK_RESPONSE_CANCEL);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(si->dlg));
	gtk_container_set_border_width(GTK_CONTAINER(area), 18);
	gtk_box_set_spacing(GTK_BOX(area), 8);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	GtkWidget *sp = gtk_spinner_new();
	gtk_spinner_start(GTK_SPINNER(sp));
	gtk_box_pack_start(GTK_BOX(row), sp, FALSE, FALSE, 0);
	GtkWidget *h = gtk_label_new("Finish signing in in Browser…");
	add_class(h, "big");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_box_pack_start(GTK_BOX(row), h, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(area), row, FALSE, FALSE, 0);
	char *t = g_strdup_printf("Mail opened %s’s sign-in page in Browser. Sign in there%s%s and allow Mail access; "
				  "this closes by itself when you’re done.", oauth_name(svc), email && *email ? " as " : "",
				  email ? email : "");
	gtk_box_pack_start(GTK_BOX(area), note(t), FALSE, FALSE, 0);
	g_free(t);
	t = g_strdup_printf("Mail never sees your %s password: only %s’s page does.", oauth_name(svc), oauth_name(svc));
	gtk_box_pack_start(GTK_BOX(area), note(t), FALSE, FALSE, 0);
	g_free(t);
	g_signal_connect(si->dlg, "response", G_CALLBACK(on_signin_response), si);
	g_signal_connect(si->dlg, "delete-event", G_CALLBACK(on_signin_delete), si);
	gtk_widget_show_all(si->dlg);
	return TRUE;
}

/* ---- An account whose sign-in has ended: sign in again ---- */

static void again_done(const char *refresh, const char *access, int expires_in, const GError *err, gpointer u)
{
	char *id = u;
	Account *a = account_by_id(id);
	if (a && !err) {
		const char *svc = oauth_service_for(a);
		char *label = g_strdup_printf("Mail sign-in (%s)", oauth_name(svc));
		GError *e = NULL;
		if (!secret_store_labelled(a->id, refresh, label, &e)) {
			message_dialog(main_window, GTK_MESSAGE_WARNING, "Mail couldn’t keep the sign-in.", e ? e->message : NULL);
			g_clear_error(&e);
		} else {
			oauth_remember(a->id, access, expires_in);
			if (!a->oauth) {
				a->oauth = TRUE;
				accounts_save();
			}
			g_clear_pointer(&a->status, g_free);
			sync_restart(a);
			window_show_status(a);
		}
		g_free(label);
	} else if (a && err && err->code != MAIL_ERR_CANCELLED) {
		message_dialog(main_window, GTK_MESSAGE_WARNING, "Mail isn’t signed in.", err->message);
	}
	if (asking)
		g_hash_table_remove(asking, id);
	g_free(id);
}

static void signin_again_sheet(GtkWindow *parent, char *id, const char *svc, const char *why)
{
	Account *a = account_by_id(id);
	const char *name = oauth_name(svc);
	char *b = g_strdup_printf("Sign in with %s…", name);
	GtkWidget *d = gtk_dialog_new_with_buttons("Sign In", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, b, GTK_RESPONSE_OK, NULL);
	g_free(b);
	add_class(d, "g4mail-aux");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 18);
	gtk_box_set_spacing(GTK_BOX(area), 8);
	char *t = g_strdup_printf(a->oauth ? "Sign in to %s again." : "Sign in with %s.", name);
	GtkWidget *h = gtk_label_new(t);
	g_free(t);
	add_class(h, "big");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_box_pack_start(GTK_BOX(area), h, FALSE, FALSE, 0);
	t = a->oauth ? g_strdup_printf("Mail is no longer signed in to %s for %s, so it can’t get or send your mail. "
				       "Sign in again in Browser to carry on.", name, a->email)
		     : g_strdup_printf("%s only lets mail programs sign in through its own page, in Browser: a password won’t "
				       "work for %s.", name, a->email);
	gtk_box_pack_start(GTK_BOX(area), note(t), FALSE, FALSE, 0);
	g_free(t);
	if (why) {
		/* (the worker's words already name the provider) */
		gtk_box_pack_start(GTK_BOX(area), note(why), FALSE, FALSE, 0);
	}
	gtk_widget_show_all(d);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	a = account_by_id(id);
	if (r != GTK_RESPONSE_OK || !a || !signin_start(parent, svc, a->email, again_done, id)) {
		g_hash_table_remove(asking, id);
		g_free(id);
	}
}

void password_sheet(GtkWindow *parent, Account *a, const char *why)
{
	if (!asking)
		asking = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	if (g_hash_table_contains(asking, a->id))
		return;
	char *id = g_strdup(a->id);
	g_hash_table_add(asking, g_strdup(id));
	const AppPassword *apw = app_password_for(a);
	const Provider *prov = provider_for_account(a);
	const char *svc = oauth_service_for_provider(prov);
	if ((a->oauth || (prov && prov->needs_oauth)) && svc && oauth_configured(svc)) {
		/* signed in with Google or Microsoft (or only that works): sign in again; the
		 * sheet's done callback lets go of id */
		signin_again_sheet(parent, id, svc, why);
		return;
	}
	if (a->oauth && apw) {
		/* (this G4 Linux can't sign in with Google any more: an app password instead) */
		a->oauth = FALSE;
		accounts_save();
	} else if (prov && prov->needs_oauth) {
		message_dialog(parent, GTK_MESSAGE_INFO, "Outlook sign-in arrives in an update.",
			       "Microsoft lets mail programs sign in to Outlook.com, Hotmail and Live addresses only through its own "
			       "sign-in page, and Mail’s sign-in for Microsoft comes in an update to G4 Linux. Until then, you can "
			       "read your mail at outlook.com in Browser.");
		g_hash_table_remove(asking, id);
		g_free(id);
		return;
	}
	if (apw) {
		/* only an app password works there: say so, and how to get one */
		app_password_sheet(parent, id, apw, why);
		g_hash_table_remove(asking, id);
		g_free(id);
		return;
	}
	GtkWidget *d = gtk_dialog_new_with_buttons("Password", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "Cancel",
						   GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_OK, NULL);
	add_class(d, "g4mail-aux");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 18);
	gtk_box_set_spacing(GTK_BOX(area), 8);
	char *t = g_strdup_printf("Enter the password for “%s”.", a->email);
	GtkWidget *h = gtk_label_new(t);
	g_free(t);
	add_class(h, "big");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_box_pack_start(GTK_BOX(area), h, FALSE, FALSE, 0);
	if (why) {
		char *w = g_strdup_printf("The server said: %s", why);
		gtk_box_pack_start(GTK_BOX(area), note(w), FALSE, FALSE, 0);
		g_free(w);
	}
	const Provider *p = provider_by_id(a->provider);
	if (p && p->note)
		gtk_box_pack_start(GTK_BOX(area), note(p->note), FALSE, FALSE, 0);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(e), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_box_pack_start(GTK_BOX(area), e, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(area), note(secret_where()), FALSE, FALSE, 0);
	gtk_widget_show_all(d);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	Account *still = account_by_id(id);
	if (r == GTK_RESPONSE_OK && still && *gtk_entry_get_text(GTK_ENTRY(e))) {
		GError *err = NULL;
		if (!secret_store(still->id, gtk_entry_get_text(GTK_ENTRY(e)), &err)) {
			message_dialog(parent, GTK_MESSAGE_WARNING, "Mail couldn’t keep the password.", err ? err->message : NULL);
			g_clear_error(&err);
		} else {
			g_clear_pointer(&still->status, g_free);
			sync_restart(still);
			window_show_status(still);
		}
	}
	/* the entry's text, gone */
	gtk_entry_set_text(GTK_ENTRY(e), "");
	gtk_widget_destroy(d);
	g_hash_table_remove(asking, id);
	g_free(id);
}

void account_info_sheet(GtkWindow *parent, Account *a)
{
	GtkWidget *d = gtk_dialog_new_with_buttons(a->desc, parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   a->oauth ? "Sign In Again…" : "Change Password…", 2, "Try Again", 1, "Close",
						   GTK_RESPONSE_CLOSE, NULL);
	add_class(d, "g4mail-aux");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CLOSE);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 18);
	gtk_box_set_spacing(GTK_BOX(area), 8);
	GtkWidget *h = gtk_label_new(a->desc);
	add_class(h, "big");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_box_pack_start(GTK_BOX(area), h, FALSE, FALSE, 0);
	char *who = g_strdup_printf("%s · %s:%d (IMAP) and %s:%d (SMTP)", a->email, a->imap_host, a->imap_port, a->smtp_host, a->smtp_port);
	gtk_box_pack_start(GTK_BOX(area), note(who), FALSE, FALSE, 0);
	g_free(who);
	if (a->status) {
		char *s = g_strdup_printf("Problem: %s", a->status);
		gtk_box_pack_start(GTK_BOX(area), note(s), FALSE, FALSE, 0);
		g_free(s);
	}
	char *tls = a->tls_summary ? g_strdup_printf("Last connected securely with %s.", a->tls_summary)
				   : g_strdup("Not connected yet.");
	gtk_box_pack_start(GTK_BOX(area), note(tls), FALSE, FALSE, 0);
	g_free(tls);
	gtk_widget_show_all(d);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	if (r == 1) {
		g_clear_pointer(&a->status, g_free);
		sync_restart(a);
		window_show_status(a);
	} else if (r == 2) {
		password_sheet(parent, a, NULL);
	}
}

/* ======================================================================== */
/* Adding an account                                                        */
/* ======================================================================== */

typedef struct {
	GtkWidget *dlg, *stack, *name, *email, *password, *note_l, *status, *spinner, *signin, *manual;
	GtkWidget *ihost, *iport, *isec, *iuser, *ohost, *oport, *osec, *ouser;
	GtkWidget *provider_list;
	const Provider *provider;
	GtkWidget *ap_holder, *pw_caption, *where;
	int mode;                      /* M_...: what the form asks for */
	const Provider *shown;         /* the provider it's showing that for */
	const AppPassword *apw;        /* M_APW: the provider's app passwords, asked for up front */
	const char *svc;               /* M_OAUTH: "google" or "microsoft" */
	gboolean prefer_apw;           /* Google: "Use an app password instead" */
	gboolean busy, manual_shown;
	/* signed in in the browser: pass is the access token */
	gboolean bearer;
	char *refresh;
	int expires_in;
	/* the thread's answer */
	Account *a;
	char *pass;
	GError *err;
	CertInfo *cert;
	char *log;
	gboolean ok;
	GThread *thread;
} Setup;

static gboolean setup_done_cb(gpointer u);

enum { M_NONE, M_PLAIN, M_APW, M_OAUTH, M_SOON };

static void setup_free(Setup *s)
{
	account_free(s->a);
	wipe_free(s->pass);
	wipe_free(s->refresh);
	g_clear_error(&s->err);
	cert_info_free(s->cert);
	g_free(s->log);
	g_free(s);
}

static Account *setup_account(Setup *s)
{
	Account *a = account_new();
	a->name = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(s->name))));
	a->email = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(s->email))));
	g_free(a->provider);
	a->provider = g_strdup(s->provider ? s->provider->id : "other");
	if (s->manual_shown) {
#define T(e) g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(e))))
		a->imap_host = T(s->ihost);
		a->imap_user = T(s->iuser);
		a->smtp_host = T(s->ohost);
		a->smtp_user = T(s->ouser);
#undef T
		a->imap_port = atoi(gtk_entry_get_text(GTK_ENTRY(s->iport)));
		a->smtp_port = atoi(gtk_entry_get_text(GTK_ENTRY(s->oport)));
		a->imap_sec = !g_strcmp0(gtk_combo_box_get_active_id(GTK_COMBO_BOX(s->isec)), "starttls") ? SEC_STARTTLS : SEC_TLS;
		a->smtp_sec = !g_strcmp0(gtk_combo_box_get_active_id(GTK_COMBO_BOX(s->osec)), "starttls") ? SEC_STARTTLS : SEC_TLS;
	}
	return a;
}

/* In a thread: find the settings, log in by IMAP, log in by SMTP. */
static gpointer setup_thread(gpointer u)
{
	Setup *s = u;
	Account *a = s->a;
	GString *log = g_string_new(NULL);
	gboolean ok = TRUE;
	if (!a->imap_host || !*a->imap_host)
		ok = autoconfig_find(a, log, &s->err);
	if (ok) {
		const char *user = a->imap_user && *a->imap_user ? a->imap_user : a->email;
		Imap *im = imap_connect(a->imap_host, a->imap_port, a->imap_sec == SEC_TLS, user, s->pass, s->bearer, &s->err);
		if (!im) {
			ok = FALSE;
			if (s->err->code == MAIL_ERR_CERT)
				s->cert = conn_take_cert_problem();
		} else {
			g_free(a->tls_summary);
			a->tls_summary = g_strdup(imap_tls_summary(im));
			imap_close(im);
		}
	}
	if (ok) {
		const char *user = a->smtp_user && *a->smtp_user ? a->smtp_user : a->email;
		ok = smtp_check(a->smtp_host, a->smtp_port, a->smtp_sec == SEC_TLS, user, s->pass, s->bearer, &s->err);
		if (!ok && s->err->code == MAIL_ERR_CERT)
			s->cert = conn_take_cert_problem();
		if (!ok)
			g_prefix_error(&s->err, "Sending mail: ");
	}
	s->log = g_string_free(log, FALSE);
	s->ok = ok;
	/* the main loop takes it from here (and joins this thread) */
	g_main_context_invoke(NULL, setup_done_cb, s);
	return GINT_TO_POINTER(ok);
}

static void set_busy(Setup *s, gboolean busy, const char *text)
{
	s->busy = busy;
	gtk_widget_set_sensitive(s->signin, !busy && s->mode != M_SOON);
	if (busy)
		gtk_spinner_start(GTK_SPINNER(s->spinner));
	else
		gtk_spinner_stop(GTK_SPINNER(s->spinner));
	gtk_label_set_text(GTK_LABEL(s->status), text ? text : "");
}

static void show_manual(Setup *s, Account *a)
{
	s->manual_shown = TRUE;
	gtk_entry_set_text(GTK_ENTRY(s->ihost), a && a->imap_host ? a->imap_host : "");
	gtk_entry_set_text(GTK_ENTRY(s->ohost), a && a->smtp_host ? a->smtp_host : "");
	const char *email = gtk_entry_get_text(GTK_ENTRY(s->email));
	gtk_entry_set_text(GTK_ENTRY(s->iuser), a && a->imap_user ? a->imap_user : email);
	gtk_entry_set_text(GTK_ENTRY(s->ouser), a && a->smtp_user ? a->smtp_user : email);
	char p[16];
	g_snprintf(p, sizeof p, "%d", a && a->imap_port ? a->imap_port : 993);
	gtk_entry_set_text(GTK_ENTRY(s->iport), p);
	g_snprintf(p, sizeof p, "%d", a && a->smtp_port ? a->smtp_port : 465);
	gtk_entry_set_text(GTK_ENTRY(s->oport), p);
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->isec), a && a->imap_sec == SEC_STARTTLS ? "starttls" : "tls");
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->osec), a && a->smtp_sec == SEC_STARTTLS ? "starttls" : "tls");
	gtk_widget_show_all(s->manual);
}

static void start_signin(Setup *s);

static void destroy_child(GtkWidget *w, gpointer u)
{
	(void)u;
	gtk_widget_destroy(w);
}

/* The provider the form is for: the address's, once it names one Mail knows (a Gmail
 * address typed under Other is still Google's); else the one chosen. */
static const Provider *setup_provider(Setup *s)
{
	const Provider *p = provider_for_email(gtk_entry_get_text(GTK_ENTRY(s->email)));
	return p ? p : s->provider;
}

static void setup_update_provider(Setup *s, gboolean force);

static gboolean on_setup_link(GtkLabel *l, const char *uri, Setup *s)
{
	(void)l;
	s->prefer_apw = !strcmp(uri, "app-password");
	setup_update_provider(s, TRUE);
	return TRUE;
}

static GtkWidget *link_label(Setup *s, const char *uri, const char *text)
{
	char *m = g_markup_printf_escaped("<a href=\"%s\">%s</a>", uri, text);
	GtkWidget *l = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(l), m);
	g_free(m);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_widget_set_margin_top(l, 2);
	add_class(l, "note");
	g_signal_connect(l, "activate-link", G_CALLBACK(on_setup_link), s);
	return l;
}

/* Google and Microsoft: sign in in the browser (or, without G4 Linux's registration
 * with Microsoft yet, say that it's coming) */
static GtkWidget *oauth_panel(Setup *s, const Provider *p, const char *svc, gboolean ready)
{
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	add_class(v, "app-password");
	const char *name = oauth_name(svc);
	char *t = ready ? g_strdup_printf("Sign in with your %s.", !strcmp(svc, "google") ? "Google Account" : "Microsoft account")
			: g_strdup("Outlook sign-in arrives in an update.");
	GtkWidget *h = gtk_label_new(t);
	g_free(t);
	add_class(h, "big");
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_label_set_line_wrap(GTK_LABEL(h), TRUE);
	gtk_box_pack_start(GTK_BOX(v), h, FALSE, FALSE, 0);
	t = ready ? g_strdup_printf("Mail opens %s’s sign-in page in Browser. Sign in there and allow Mail to read and send your "
				    "mail; Mail carries on by itself when you’re done. Mail never sees your %s password.", name, name)
		  : g_strdup("Microsoft lets mail programs sign in to Outlook.com, Hotmail and Live addresses only through its own "
			     "sign-in page, and Mail’s sign-in for Microsoft comes in an update to G4 Linux. Until then, you can "
			     "read your mail at outlook.com in Browser.");
	gtk_box_pack_start(GTK_BOX(v), note(t), FALSE, FALSE, 0);
	g_free(t);
	if (ready && p && p->app_password)
		gtk_box_pack_start(GTK_BOX(v), link_label(s, "app-password", "Use an app password instead"), FALSE, FALSE, 0);
	return v;
}

/* What the form asks for, before anything is tried:
 *   M_OAUTH  Google or Microsoft, with G4 Linux registered with them: Sign in with ...
 *   M_SOON   Microsoft before that: it says sign-in arrives in an update
 *   M_APW    a provider that takes only app passwords: why, three steps, the button to
 *            the page, and the field becomes App Password
 *   M_PLAIN  the rest: a password */
static void setup_update_provider(Setup *s, gboolean force)
{
	const Provider *p = setup_provider(s);
	const char *svc = oauth_service_for_provider(p);
	gboolean ready = svc && oauth_configured(svc);
	int mode = ready && !(s->prefer_apw && p->app_password) ? M_OAUTH
		 : svc && !ready && p->needs_oauth ? M_SOON
		 : p && p->app_password ? M_APW : M_PLAIN;
	if (!force && mode == s->mode && p == s->shown)
		return;
	s->mode = mode;
	s->shown = p;
	s->apw = mode == M_APW ? p->app_password : NULL;
	s->svc = mode == M_OAUTH ? svc : NULL;
	gtk_container_foreach(GTK_CONTAINER(s->ap_holder), destroy_child, NULL);
	if (mode == M_PLAIN) {
		gtk_widget_hide(s->ap_holder);
		gtk_label_set_text(GTK_LABEL(s->note_l), p && p->note ? p->note : "Mail looks up the settings for your address.");
		gtk_widget_show(s->note_l);
	} else {
		if (mode == M_APW) {
			gtk_box_pack_start(GTK_BOX(s->ap_holder), app_password_panel(s->apw), FALSE, FALSE, 0);
			if (ready) {
				char *t = g_strdup_printf("Sign in with %s instead", oauth_name(svc));
				gtk_box_pack_start(GTK_BOX(s->ap_holder), link_label(s, "oauth", t), FALSE, FALSE, 0);
				g_free(t);
			}
		} else {
			gtk_box_pack_start(GTK_BOX(s->ap_holder), oauth_panel(s, p, svc, mode == M_OAUTH), FALSE, FALSE, 0);
		}
		gtk_widget_show_all(s->ap_holder);
		gtk_widget_hide(s->note_l);
	}
	/* the password's row: not there for a sign-in in the browser */
	gboolean pw = mode == M_PLAIN || mode == M_APW;
	gtk_widget_set_visible(s->password, pw);
	gtk_widget_set_visible(s->pw_caption, pw);
	gtk_entry_set_activates_default(GTK_ENTRY(s->email), mode == M_OAUTH);   /* (Return: sign in) */
	gtk_label_set_text(GTK_LABEL(s->where), secret_where_kind(mode == M_OAUTH));
	gtk_widget_set_visible(s->where, mode != M_SOON);
	gtk_label_set_text(GTK_LABEL(s->pw_caption), mode == M_APW ? "App Password:" : "Password:");
	char *ph = s->apw && s->apw->length ? g_strdup_printf("%d characters", s->apw->length) : NULL;
	gtk_entry_set_placeholder_text(GTK_ENTRY(s->password), ph);
	g_free(ph);
	char *b = mode == M_OAUTH ? g_strdup_printf("Sign in with %s…", oauth_name(svc)) : g_strdup("Sign In");
	gtk_button_set_label(GTK_BUTTON(s->signin), b);
	g_free(b);
	gtk_widget_set_sensitive(s->signin, mode != M_SOON && !s->busy);
	gtk_widget_set_visible(s->signin, mode != M_SOON);   /* (nothing to sign in to yet) */
	gtk_label_set_text(GTK_LABEL(s->status), "");
}

static gboolean setup_done_cb(gpointer u)
{
	Setup *s = u;
	g_thread_join(s->thread);
	s->thread = NULL;
	gboolean ok = s->ok;
	if (ok) {
		Account *a = s->a;
		s->a = NULL;
		if (!a->desc || !*a->desc) {
			g_free(a->desc);
			a->desc = g_strdup(s->provider && s->provider->imap_host ? s->provider->label : a->email);
		}
		a->oauth = s->bearer;
		g_ptr_array_add(accounts, a);
		accounts_save();       /* (gives it its id) */
		GError *e = NULL;
		if (s->bearer) {
			/* the refresh token where the password would be; the access token in memory */
			char *label = g_strdup_printf("Mail sign-in (%s)", oauth_name(oauth_service_for(a)));
			if (!secret_store_labelled(a->id, s->refresh, label, &e)) {
				message_dialog(GTK_WINDOW(s->dlg), GTK_MESSAGE_WARNING, "Mail couldn’t keep the sign-in.", e ? e->message : NULL);
				g_clear_error(&e);
			}
			g_free(label);
			oauth_remember(a->id, s->pass, s->expires_in);
		} else if (!secret_store(a->id, s->pass, &e)) {
			message_dialog(GTK_WINDOW(s->dlg), GTK_MESSAGE_WARNING, "Mail couldn’t keep the password.", e ? e->message : NULL);
			g_clear_error(&e);
		}
		if (accounts->len == 1)
			set_setting_str("default-account", a->id);
		sync_start(a);
		window_accounts_changed();
		if (prefs_win) {
			fill_account_list();
		}
		gtk_widget_destroy(s->dlg);
		setup_free(s);
		return G_SOURCE_REMOVE;
	}
	g_clear_pointer(&s->log, g_free);
	set_busy(s, FALSE, NULL);
	if (s->cert) {
		CertInfo *c = s->cert;
		s->cert = NULL;
		gboolean trusted = cert_ask(GTK_WINDOW(s->dlg), c);
		cert_info_free(c);
		if (trusted) {
			/* again, with the same settings, now the certificate is chosen */
			Account *a = s->a;
			s->a = NULL;
			show_manual(s, a);
			account_free(a);
			start_signin(s);
			return G_SOURCE_REMOVE;
		}
		gtk_label_set_text(GTK_LABEL(s->status), "Not connected: the server’s certificate wasn’t trusted.");
	} else {
		const char *msg = s->err ? s->err->message : "Mail couldn’t sign in.";
		gboolean auth = s->err && s->err->code == MAIL_ERR_AUTH;
		const Provider *found = auth ? provider_for_account(s->a) : NULL;
		const AppPassword *apw = auth ? app_password_for(s->a) : NULL;
		char *t;
		if (s->bearer) {
			/* signed in, but the mail server said no */
			const char *name = oauth_name(s->svc);
			t = g_strdup_printf("You’re signed in to %s, but its mail server didn’t let Mail in: %s%s", name, msg,
					    s->svc && !strcmp(s->svc, "microsoft")
						    ? " (In Outlook.com’s settings, under Forwarding and IMAP, let devices and apps use IMAP.)"
						    : "");
		} else if (found && s->mode == M_PLAIN && (found->app_password || found->needs_oauth || oauth_service_for_provider(found))) {
			/* found only by looking the address up (your own domain, its mail kept by
			 * Google or Microsoft): now the form asks for what they take, and says how */
			s->provider = found;
			setup_update_provider(s, TRUE);
			gtk_entry_set_text(GTK_ENTRY(s->password), "");
			const char *who = oauth_service_for_provider(found) ? oauth_name(oauth_service_for_provider(found)) : found->label;
			t = g_strdup_printf(s->mode == M_OAUTH ? "Your address’s mail is kept by %s: sign in with %s above. (%s said: %s)"
				: s->mode == M_APW ? "Your address’s mail is kept by %s, which needs an app password. (%s said: %s)"
						   : "Your address’s mail is kept by %s. (%s said: %s)",
				who, who, who, msg);
		} else if (apw) {
			t = g_strdup_printf("%s didn’t accept that app password. Check you copied all of it, or make a new one, "
					    "and paste it above. (%s said: %s)", apw->who, apw->who, msg);
		} else if (auth) {
			t = g_strdup_printf("The name or password was refused. %s", s->provider && s->provider->note ? s->provider->note : "");
		} else {
			t = g_strdup(msg);
		}
		gtk_label_set_text(GTK_LABEL(s->status), t);
		g_free(t);
	}
	/* show what was tried, to change by hand (not when it's only the app password a
	 * provider Mail knows refused: its settings are right) */
	gboolean known = s->a && provider_for_account(s->a) && s->err && s->err->code == MAIL_ERR_AUTH;
	if (!s->manual_shown && !known && !s->bearer)
		show_manual(s, s->a);
	account_free(s->a);
	s->a = NULL;
	g_clear_error(&s->err);
	/* (a sign-in the server refused is started again from the browser) */
	s->bearer = FALSE;
	wipe_free(s->refresh);
	s->refresh = NULL;
	wipe_free(s->pass);
	s->pass = NULL;
	return G_SOURCE_REMOVE;
}

/* Back from the browser: tokens (then the servers are tried with the access token, as
 * with a password), or why not. */
static void setup_signed_in(const char *refresh, const char *access, int expires_in, const GError *err, gpointer u)
{
	Setup *s = u;
	if (err) {
		set_busy(s, FALSE, err->code == MAIL_ERR_CANCELLED ? NULL : err->message);
		return;
	}
	wipe_free(s->pass);
	wipe_free(s->refresh);
	s->pass = g_strdup(access);
	s->refresh = g_strdup(refresh);
	s->expires_in = expires_in;
	s->bearer = TRUE;
	account_free(s->a);
	s->a = setup_account(s);
	/* the provider's own servers (an address at your own domain too) */
	account_use_provider(s->a, setup_provider(s));
	set_busy(s, TRUE, "Signed in. Checking your mail…");
	s->thread = g_thread_new("mail-setup", setup_thread, s);
}

static void start_signin(Setup *s)
{
	const char *email = gtk_entry_get_text(GTK_ENTRY(s->email));
	const char *pass = gtk_entry_get_text(GTK_ENTRY(s->password));
	if (!addr_valid(email)) {
		gtk_label_set_text(GTK_LABEL(s->status), "Enter your email address.");
		return;
	}
	if (s->mode == M_SOON)
		return;
	if (s->mode == M_OAUTH) {
		char *em = g_strstrip(g_strdup(email));
		if (signin_start(GTK_WINDOW(s->dlg), s->svc, em, setup_signed_in, s))
			set_busy(s, TRUE, "Waiting for you to sign in in Browser…");
		g_free(em);
		return;
	}
	if (s->apw) {
		/* as Google shows it, "abcd efgh ijkl mnop": the spaces aren't part of it */
		char *clean = app_password_clean(pass);
		char *bad = app_password_problem(s->apw, clean);
		if (bad) {
			gtk_label_set_text(GTK_LABEL(s->status), bad);
			g_free(bad);
			wipe_free(clean);
			return;
		}
		wipe_free(s->pass);
		s->pass = clean;
	} else {
		if (!*pass) {
			gtk_label_set_text(GTK_LABEL(s->status), "Enter your password.");
			return;
		}
		wipe_free(s->pass);
		s->pass = g_strdup(pass);
	}
	account_free(s->a);
	s->a = setup_account(s);
	set_busy(s, TRUE, s->manual_shown ? "Signing in…" : "Looking up your provider’s settings…");
	/* the work in a thread, which can't touch GTK: it hands back to the main loop */
	s->thread = g_thread_new("mail-setup", setup_thread, s);
}

static void on_setup_response(GtkDialog *d, int r, Setup *s)
{
	(void)d;
	if (r == 1) {
		if (!s->busy)
			start_signin(s);
		return;
	}
	if (r == 2) {
		/* Continue: from the providers to the form */
		GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(s->provider_list));
		int i = row ? gtk_list_box_row_get_index(row) : -1;
		s->provider = i >= 0 && providers[i].id ? &providers[i] : NULL;
		gtk_widget_show(s->signin);
		setup_update_provider(s, TRUE);
		gtk_stack_set_visible_child_name(GTK_STACK(s->stack), "form");
		gtk_widget_hide(gtk_dialog_get_widget_for_response(GTK_DIALOG(s->dlg), 2));
		gtk_dialog_set_default_response(GTK_DIALOG(s->dlg), 1);
		gtk_widget_grab_focus(s->name);
		return;
	}
	if (s->busy)
		return;   /* (wait for the thread) */
	gtk_widget_destroy(s->dlg);
	setup_free(s);
}

static void on_setup_email_changed(GtkEditable *e, Setup *s)
{
	(void)e;
	setup_update_provider(s, FALSE);
}

static void on_provider_activated(GtkListBox *l, GtkListBoxRow *r, Setup *s)
{
	(void)l;
	(void)r;
	on_setup_response(GTK_DIALOG(s->dlg), 2, s);
}

void setup_account_sheet(GtkWindow *parent)
{
	Setup *s = g_new0(Setup, 1);
	s->dlg = gtk_dialog_new();
	gtk_window_set_title(GTK_WINDOW(s->dlg), "Add Account");
	gtk_window_set_transient_for(GTK_WINDOW(s->dlg), parent);
	gtk_window_set_modal(GTK_WINDOW(s->dlg), TRUE);
	gtk_window_set_default_size(GTK_WINDOW(s->dlg), 480, 470);
	add_class(s->dlg, "g4mail-aux");
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(s->dlg));
	s->stack = gtk_stack_new();
	gtk_box_pack_start(GTK_BOX(area), s->stack, TRUE, TRUE, 0);

	/* the providers */
	GtkWidget *pv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(pv), 16);
	GtkWidget *ph = gtk_label_new("Choose a Mail account provider…");
	add_class(ph, "big");
	gtk_label_set_xalign(GTK_LABEL(ph), 0);
	gtk_box_pack_start(GTK_BOX(pv), ph, FALSE, FALSE, 0);
	s->provider_list = gtk_list_box_new();
	for (int i = 0; providers[i].id; i++) {
		GtkWidget *l = gtk_label_new(providers[i].label);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		GtkWidget *b = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
		add_class(b, "provider");
		gtk_box_pack_start(GTK_BOX(b), l, TRUE, TRUE, 0);
		gtk_list_box_insert(GTK_LIST_BOX(s->provider_list), b, -1);
	}
	GtkWidget *other = gtk_label_new("Other Mail Account…");
	gtk_label_set_xalign(GTK_LABEL(other), 0);
	GtkWidget *ob = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(ob, "provider");
	gtk_box_pack_start(GTK_BOX(ob), other, TRUE, TRUE, 0);
	gtk_list_box_insert(GTK_LIST_BOX(s->provider_list), ob, -1);
	gtk_list_box_select_row(GTK_LIST_BOX(s->provider_list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(s->provider_list), 0));
	/* chosen, then Continue (or a double-click), as on the Mac */
	gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(s->provider_list), FALSE);
	g_signal_connect(s->provider_list, "row-activated", G_CALLBACK(on_provider_activated), s);
	GtkWidget *psc = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(psc), GTK_SHADOW_IN);
	gtk_container_add(GTK_CONTAINER(psc), s->provider_list);
	gtk_box_pack_start(GTK_BOX(pv), psc, TRUE, TRUE, 0);
	gtk_stack_add_named(GTK_STACK(s->stack), pv, "providers");

	/* the form */
	GtkWidget *fv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(fv), 16);
	GtkWidget *fh = gtk_label_new("Add a Mail Account");
	add_class(fh, "big");
	gtk_label_set_xalign(GTK_LABEL(fh), 0);
	gtk_box_pack_start(GTK_BOX(fv), fh, FALSE, FALSE, 0);
	s->note_l = note("");
	gtk_box_pack_start(GTK_BOX(fv), s->note_l, FALSE, FALSE, 0);
	s->ap_holder = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(fv), s->ap_holder, FALSE, FALSE, 0);
	GtkWidget *g = form();
	gtk_container_set_border_width(GTK_CONTAINER(g), 0);
	s->name = entry_with(g_get_real_name() && strcmp(g_get_real_name(), "Unknown") ? g_get_real_name() : "", 250);
	s->email = entry_with("", 250);
	gtk_entry_set_placeholder_text(GTK_ENTRY(s->email), "you@example.com");
	gtk_entry_set_input_purpose(GTK_ENTRY(s->email), GTK_INPUT_PURPOSE_EMAIL);
	s->password = entry_with("", 250);
	gtk_entry_set_visibility(GTK_ENTRY(s->password), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(s->password), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_activates_default(GTK_ENTRY(s->password), TRUE);
	form_row(g, 0, "Name:", s->name);
	form_row(g, 1, "Email Address:", s->email);
	form_row(g, 2, NULL, s->password);
	s->pw_caption = caption("Password:");
	gtk_grid_attach(GTK_GRID(g), s->pw_caption, 0, 2, 1, 1);
	g_signal_connect(s->email, "changed", G_CALLBACK(on_setup_email_changed), s);
	gtk_box_pack_start(GTK_BOX(fv), g, FALSE, FALSE, 4);
	s->manual = form();
	gtk_container_set_border_width(GTK_CONTAINER(s->manual), 0);
	int r = 0;
	GtkWidget *mh = gtk_label_new("Incoming (IMAP)");
	gtk_label_set_xalign(GTK_LABEL(mh), 0);
	add_class(mh, "note");
	gtk_grid_attach(GTK_GRID(s->manual), mh, 1, r++, 1, 1);
	form_row(s->manual, r++, "Server:", s->ihost = entry_with("", 250));
	GtkWidget *pb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_box_pack_start(GTK_BOX(pb), s->iport = entry_with("993", 60), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pb), s->isec = sec_combo(SEC_TLS), FALSE, FALSE, 0);
	form_row(s->manual, r++, "Port:", pb);
	form_row(s->manual, r++, "User Name:", s->iuser = entry_with("", 250));
	mh = gtk_label_new("Outgoing (SMTP)");
	gtk_label_set_xalign(GTK_LABEL(mh), 0);
	add_class(mh, "note");
	gtk_grid_attach(GTK_GRID(s->manual), mh, 1, r++, 1, 1);
	form_row(s->manual, r++, "Server:", s->ohost = entry_with("", 250));
	pb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_box_pack_start(GTK_BOX(pb), s->oport = entry_with("465", 60), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pb), s->osec = sec_combo(SEC_TLS), FALSE, FALSE, 0);
	form_row(s->manual, r++, "Port:", pb);
	form_row(s->manual, r++, "User Name:", s->ouser = entry_with("", 250));
	GtkWidget *msc = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(msc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(msc), TRUE);
	gtk_container_add(GTK_CONTAINER(msc), s->manual);
	gtk_box_pack_start(GTK_BOX(fv), msc, TRUE, TRUE, 0);
	GtkWidget *st = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	s->spinner = gtk_spinner_new();
	gtk_box_pack_start(GTK_BOX(st), s->spinner, FALSE, FALSE, 0);
	s->status = note("");
	gtk_box_pack_start(GTK_BOX(st), s->status, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(fv), st, FALSE, FALSE, 0);
	s->where = note(secret_where());
	gtk_box_pack_start(GTK_BOX(fv), s->where, FALSE, FALSE, 0);
	gtk_stack_add_named(GTK_STACK(s->stack), fv, "form");

	gtk_dialog_add_button(GTK_DIALOG(s->dlg), "Cancel", GTK_RESPONSE_CANCEL);
	gtk_dialog_add_button(GTK_DIALOG(s->dlg), "Continue", 2);
	s->signin = gtk_dialog_add_button(GTK_DIALOG(s->dlg), "Sign In", 1);
	gtk_dialog_set_default_response(GTK_DIALOG(s->dlg), 2);
	g_signal_connect(s->dlg, "response", G_CALLBACK(on_setup_response), s);
	gtk_widget_show_all(s->dlg);
	gtk_widget_hide(s->manual);
	gtk_widget_hide(s->signin);
	gtk_stack_set_visible_child_name(GTK_STACK(s->stack), "providers");
}
