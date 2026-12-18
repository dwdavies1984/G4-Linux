/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Writing: a new message, a reply (to the sender, or to everyone), a forward, or a
 * draft opened again. Plain text in UTF-8. The account's signature goes in (above the
 * quoted message, as the Mac does). Attachments come from the paperclip, from files
 * dropped on the window, from `g4-mail --attach` (Files' Share), and a forward
 * carries the original's. Addresses complete from Contacts' cards and from people
 * you've written to or heard from.
 *
 * Drafts are saved to the account's Drafts mailbox on the server, 30 seconds after a
 * change and when the window closes, each save replacing the last. Sending goes by
 * SMTP in the background; then a copy goes to Sent (unless the provider keeps its
 * own), the draft is deleted, and the original is marked answered or forwarded.
 *
 * A mailto: link may fill in the addresses, subject and text, never attachments:
 * a link can't make Mail send your files. */
#include "mail.h"
#include <glib/gstdio.h>

typedef struct {
	GtkWidget *win, *to, *cc, *bcc, *subject, *from, *body, *attach_flow, *send_btn, *bcc_row, *from_row, *attach_wrap;
	GtkTextBuffer *buf;
	ComposeKind kind;
	char *in_reply_to, *references, *msgid;
	gint64 orig_msg;
	GPtrArray *attach;           /* Attach* */
	guint32 draft_uid;
	gint64 draft_folder;
	char *draft_acct;
	gboolean dirty, sending, closing;
	guint autosave;
} Compose;

static GList *composes;
static GtkListStore *known;          /* addresses to complete from */

gboolean compose_any_open(void)
{
	return composes != NULL;
}

static void add_class(GtkWidget *w, const char *c)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), c);
}

static gboolean blank(const char *s)
{
	for (; s && *s; s++)
		if (!g_ascii_isspace(*s))
			return FALSE;
	return TRUE;
}

static char *signature_block(Account *a);

static Account *chosen_account(Compose *c)
{
	const char *id = c->from ? gtk_combo_box_get_active_id(GTK_COMBO_BOX(c->from)) : NULL;
	Account *a = id ? account_by_id(id) : NULL;
	if (!a && accounts->len)
		a = accounts->pdata[0];
	return a;
}

static char *entry_text(GtkWidget *e)
{
	return g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(e))));
}

static char *body_text(Compose *c)
{
	GtkTextIter a, b;
	gtk_text_buffer_get_bounds(c->buf, &a, &b);
	return gtk_text_buffer_get_text(c->buf, &a, &b, FALSE);
}

static void set_title(Compose *c)
{
	char *s = entry_text(c->subject);
	gtk_window_set_title(GTK_WINDOW(c->win), *s ? s : "New Message");
	g_free(s);
}

/* ---- Attachments ---- */

static void refresh_attachments(Compose *c);

static void on_remove_attach(GtkButton *b, Compose *c)
{
	Attach *a = g_object_get_data(G_OBJECT(b), "attach");
	g_ptr_array_remove(c->attach, a);
	c->dirty = TRUE;
	refresh_attachments(c);
}

static void refresh_attachments(Compose *c)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(c->attach_flow));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	for (guint i = 0; i < c->attach->len; i++) {
		Attach *a = c->attach->pdata[i];
		gint64 size = a->data ? (gint64)g_bytes_get_size(a->data) : 0;
		if (!a->data) {
			GStatBuf st;
			if (g_stat(a->path, &st) == 0)
				size = st.st_size;
		}
		char *ct = g_content_type_guess(a->name, NULL, 0, NULL);
		GIcon *icon = g_content_type_get_icon(ct);
		char *sz = fmt_size(size);
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
		add_class(box, "chip");
		gtk_box_pack_start(GTK_BOX(box), gtk_image_new_from_gicon(icon, GTK_ICON_SIZE_LARGE_TOOLBAR), FALSE, FALSE, 0);
		char *t = g_strdup_printf("%s  (%s)", a->name, sz);
		GtkWidget *l = gtk_label_new(t);
		gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_MIDDLE);
		gtk_label_set_max_width_chars(GTK_LABEL(l), 34);
		gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
		GtkWidget *x = gtk_button_new_with_label("×");
		gtk_button_set_relief(GTK_BUTTON(x), GTK_RELIEF_NONE);
		gtk_widget_set_tooltip_text(x, "Remove this attachment");
		g_object_set_data(G_OBJECT(x), "attach", a);
		g_signal_connect(x, "clicked", G_CALLBACK(on_remove_attach), c);
		gtk_box_pack_start(GTK_BOX(box), x, FALSE, FALSE, 0);
		gtk_flow_box_insert(GTK_FLOW_BOX(c->attach_flow), box, -1);
		g_free(t);
		g_free(sz);
		g_object_unref(icon);
		g_free(ct);
	}
	gtk_widget_set_visible(c->attach_wrap, c->attach->len > 0);
	gtk_widget_show_all(c->attach_flow);
}

static void add_file(Compose *c, const char *path)
{
	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR))
		return;
	Attach *a = g_new0(Attach, 1);
	a->path = g_strdup(path);
	a->name = g_path_get_basename(path);
	g_ptr_array_add(c->attach, a);
	c->dirty = TRUE;
}

static void on_attach(Compose *c)
{
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Attach Files", GTK_WINDOW(c->win), GTK_FILE_CHOOSER_ACTION_OPEN,
							       "Attach", "Cancel");
	gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(fc), TRUE);
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
		GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(fc));
		for (GSList *l = files; l; l = l->next)
			add_file(c, l->data);
		g_slist_free_full(files, g_free);
		refresh_attachments(c);
	}
	g_object_unref(fc);
}

/* Pictures to attach, as the Mac's photo button offers them (the Pictures folder first). */
static void on_attach_pictures(Compose *c)
{
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Attach Pictures", GTK_WINDOW(c->win), GTK_FILE_CHOOSER_ACTION_OPEN,
							       "Attach", "Cancel");
	gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(fc), TRUE);
	GtkFileFilter *f = gtk_file_filter_new();
	gtk_file_filter_set_name(f, "Pictures");
	gtk_file_filter_add_mime_type(f, "image/*");
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), f);
	const char *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
	if (pics && g_file_test(pics, G_FILE_TEST_IS_DIR))
		gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(fc), pics);
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
		GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(fc));
		for (GSList *l = files; l; l = l->next)
			add_file(c, l->data);
		g_slist_free_full(files, g_free);
		refresh_attachments(c);
	}
	g_object_unref(fc);
}

/* GTK's own emoji chooser, at the cursor in the message. */
static void on_emoji(Compose *c)
{
	gtk_widget_grab_focus(c->body);
	g_signal_emit_by_name(c->body, "insert-emoji");
}

static void on_drop(GtkWidget *w, GdkDragContext *ctx, int x, int y, GtkSelectionData *sd, guint info, guint time, Compose *c)
{
	(void)w;
	(void)x;
	(void)y;
	(void)info;
	gchar **uris = gtk_selection_data_get_uris(sd);
	for (int i = 0; uris && uris[i]; i++) {
		char *p = g_filename_from_uri(uris[i], NULL, NULL);
		if (p)
			add_file(c, p);
		g_free(p);
	}
	g_strfreev(uris);
	refresh_attachments(c);
	gtk_drag_finish(ctx, TRUE, FALSE, time);
}

/* ---- Addresses as you type ---- */

static void load_known(void)
{
	if (known)
		return;
	known = gtk_list_store_new(1, G_TYPE_STRING);
	GPtrArray *a = contacts_addresses();
	GPtrArray *b = store_recent_addresses(ui_db, 3000);
	GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GPtrArray *lists[] = {a, b};
	for (int k = 0; k < 2; k++)
		for (guint i = 0; i < lists[k]->len; i++) {
			const char *s = lists[k]->pdata[i];
			char *low = g_utf8_strdown(s, -1);
			if (g_hash_table_contains(seen, low)) {
				g_free(low);
				continue;
			}
			g_hash_table_add(seen, low);
			GtkTreeIter it;
			gtk_list_store_insert_with_values(known, &it, -1, 0, s, -1);
		}
	g_hash_table_unref(seen);
	g_ptr_array_free(a, TRUE);
	g_ptr_array_free(b, TRUE);
}

static const char *last_token(const char *text)
{
	const char *c = strrchr(text, ',');
	c = c ? c + 1 : text;
	while (*c == ' ')
		c++;
	return c;
}

static gboolean match_addr(GtkEntryCompletion *ec, const char *key, GtkTreeIter *it, gpointer u)
{
	(void)u;
	(void)key;
	GtkWidget *e = gtk_entry_completion_get_entry(ec);
	const char *tok = last_token(gtk_entry_get_text(GTK_ENTRY(e)));
	if (strlen(tok) < 2)
		return FALSE;
	char *s = NULL;
	gtk_tree_model_get(GTK_TREE_MODEL(known), it, 0, &s, -1);
	char *ls = g_utf8_strdown(s ? s : "", -1), *lt = g_utf8_strdown(tok, -1);
	gboolean m = strstr(ls, lt) != NULL;
	g_free(ls);
	g_free(lt);
	g_free(s);
	return m;
}

static gboolean on_match(GtkEntryCompletion *ec, GtkTreeModel *m, GtkTreeIter *it, gpointer u)
{
	(void)u;
	GtkWidget *e = gtk_entry_completion_get_entry(ec);
	char *s = NULL;
	gtk_tree_model_get(m, it, 0, &s, -1);
	const char *text = gtk_entry_get_text(GTK_ENTRY(e));
	const char *tok = last_token(text);
	char *head = g_strndup(text, tok - text);
	char *n = g_strdup_printf("%s%s, ", head, s);
	gtk_entry_set_text(GTK_ENTRY(e), n);
	gtk_editable_set_position(GTK_EDITABLE(e), -1);
	g_free(n);
	g_free(head);
	g_free(s);
	return TRUE;
}

static void complete_addresses(GtkWidget *entry)
{
	load_known();
	GtkEntryCompletion *ec = gtk_entry_completion_new();
	gtk_entry_completion_set_model(ec, GTK_TREE_MODEL(known));
	gtk_entry_completion_set_text_column(ec, 0);
	gtk_entry_completion_set_match_func(ec, match_addr, NULL, NULL);
	gtk_entry_completion_set_minimum_key_length(ec, 1);
	gtk_entry_completion_set_popup_set_width(ec, FALSE);
	g_signal_connect(ec, "match-selected", G_CALLBACK(on_match), NULL);
	gtk_entry_set_completion(GTK_ENTRY(entry), ec);
	g_object_unref(ec);
}

/* ---- Building what's sent ---- */

static Outgoing *outgoing(Compose *c, gboolean with_bcc)
{
	Account *a = chosen_account(c);
	Outgoing *o = g_new0(Outgoing, 1);
	o->from_name = g_strdup(a && a->name && *a->name ? a->name : NULL);
	o->from_addr = g_strdup(a ? a->email : "");
	o->to = entry_text(c->to);
	o->cc = entry_text(c->cc);
	o->bcc = entry_text(c->bcc);
	o->subject = entry_text(c->subject);
	o->body = body_text(c);
	o->in_reply_to = g_strdup(c->in_reply_to);
	o->references = g_strdup(c->references);
	o->attachments = c->attach;
	o->include_bcc = with_bcc;
	o->msgid = g_strdup(c->msgid);
	return o;
}

static void outgoing_free(Outgoing *o)
{
	g_free(o->from_name);
	g_free(o->from_addr);
	g_free(o->to);
	g_free(o->cc);
	g_free(o->bcc);
	g_free(o->subject);
	g_free(o->body);
	g_free(o->in_reply_to);
	g_free(o->references);
	g_free(o->msgid);
	g_free(o);
}

static void compose_destroy(Compose *c)
{
	c->closing = TRUE;
	gtk_widget_destroy(c->win);
}

/* ---- Drafts ---- */

static void on_draft_saved(Event *e, gpointer u)
{
	Compose *c = u;
	if (!g_list_find(composes, c))
		return;
	if (e->code) {
		if (!c->closing)
			message_dialog(GTK_WINDOW(c->win), GTK_MESSAGE_WARNING, "The draft couldn’t be saved on the server.", e->text);
		return;
	}
	c->draft_uid = e->uid;
	c->draft_folder = e->folder;
	g_free(c->draft_acct);
	c->draft_acct = g_strdup(e->acct);
}

static void save_draft(Compose *c)
{
	Account *a = chosen_account(c);
	if (!a)
		return;
	if (!c->msgid)
		c->msgid = new_message_id(a->email);
	Outgoing *o = outgoing(c, TRUE);
	/* a draft may have half-typed addresses: keep what's there, checked or not */
	GError *e = NULL;
	GBytes *b = build_message(o, &e);
	if (!b) {
		/* addresses that aren't addresses yet: save without them rather than lose the text */
		g_clear_error(&e);
		g_free(o->to), o->to = g_strdup("");
		g_free(o->cc), o->cc = g_strdup("");
		g_free(o->bcc), o->bcc = g_strdup("");
		b = build_message(o, NULL);
	}
	if (b) {
		/* a draft from another account (From changed) leaves that account too */
		Account *old = c->draft_acct ? account_by_id(c->draft_acct) : NULL;
		guint32 replaces = old == a ? c->draft_uid : 0;
		if (old && old != a && c->draft_uid) {
			GArray *u = g_array_new(FALSE, FALSE, sizeof(guint32));
			g_array_append_val(u, c->draft_uid);
			sync_expunge(old, c->draft_folder, u);
			g_array_unref(u);
		}
		sync_append(a, ROLE_DRAFTS, b, F_SEEN | F_DRAFT, replaces, on_draft_saved, c);
		g_bytes_unref(b);
		c->dirty = FALSE;
	}
	outgoing_free(o);
}

static gboolean on_autosave(gpointer u)
{
	Compose *c = u;
	c->autosave = 0;
	if (c->dirty && !c->sending)
		save_draft(c);
	return G_SOURCE_REMOVE;
}

static void changed(Compose *c)
{
	c->dirty = TRUE;
	if (!c->autosave)
		c->autosave = g_timeout_add_seconds(30, on_autosave, c);
}

static void delete_draft(Compose *c)
{
	Account *a = c->draft_acct ? account_by_id(c->draft_acct) : NULL;
	if (!a || !c->draft_uid)
		return;
	GArray *u = g_array_new(FALSE, FALSE, sizeof(guint32));
	g_array_append_val(u, c->draft_uid);
	sync_expunge(a, c->draft_folder, u);
	store_remove_uids(ui_db, c->draft_folder, &c->draft_uid, 1);
	store_folder_recount(ui_db, c->draft_folder);
	g_array_unref(u);
	c->draft_uid = 0;
	window_update_counts();
}

/* ---- Sending ---- */

static void sent_flags(Compose *c)
{
	if (!c->orig_msg)
		return;
	Msg *m = store_msg(ui_db, c->orig_msg);
	if (!m)
		return;
	int flag = c->kind == C_FORWARD ? F_FORWARDED : F_ANSWERED;
	store_set_flags(ui_db, m->id, m->flags | flag);
	Folder *f = store_folder(ui_db, m->folder);
	Account *a = f ? account_by_id(f->account) : NULL;
	if (a) {
		GArray *u = g_array_new(FALSE, FALSE, sizeof(guint32));
		g_array_append_val(u, m->uid);
		sync_set_flags(a, m->folder, u, TRUE, flag);
		g_array_unref(u);
	}
	folder_free(f);
	msg_free(m);
}

typedef struct {
	Compose *c;
	GBytes *copy;
	char *acct;
} Sending;

static void on_sent(Event *e, gpointer u)
{
	Sending *s = u;
	Compose *c = s->c;
	Account *a = account_by_id(s->acct);
	if (!g_list_find(composes, c)) {
		g_bytes_unref(s->copy);
		g_free(s->acct);
		g_free(s);
		return;
	}
	c->sending = FALSE;
	gtk_widget_set_sensitive(c->win, TRUE);
	if (e->code) {
		set_title(c);
		if (e->cert && a)
			cert_sheet(GTK_WINDOW(c->win), a, e->cert);
		else if (e->code == 3 && a)
			/* the password, app password or sign-in was refused: ask for it (then Send again) */
			password_sheet(GTK_WINDOW(c->win), a, e->text);
		else
			message_dialog(GTK_WINDOW(c->win), GTK_MESSAGE_WARNING, "The message couldn’t be sent.", e->text);
	} else {
		if (a && !a->server_saves_sent)
			sync_append(a, ROLE_SENT, s->copy, F_SEEN, 0, NULL, NULL);
		delete_draft(c);
		sent_flags(c);
		c->dirty = FALSE;
		compose_destroy(c);
	}
	g_bytes_unref(s->copy);
	g_free(s->acct);
	g_free(s);
}

static gsize attachments_size(Compose *c)
{
	gsize n = 0;
	for (guint i = 0; i < c->attach->len; i++) {
		Attach *a = c->attach->pdata[i];
		GStatBuf st;
		if (a->data)
			n += g_bytes_get_size(a->data);
		else if (g_stat(a->path, &st) == 0)
			n += st.st_size;
	}
	return n;
}

static void on_send(Compose *c)
{
	if (c->sending)
		return;
	Account *a = chosen_account(c);
	if (!a) {
		message_dialog(GTK_WINDOW(c->win), GTK_MESSAGE_INFO, "Add an account to send mail.", NULL);
		return;
	}
	char *to = entry_text(c->to), *cc = entry_text(c->cc), *bcc = entry_text(c->bcc), *subj = entry_text(c->subject);
	gboolean nobody = !*to && !*cc && !*bcc, nosubj = !*subj;
	g_free(to);
	g_free(cc);
	g_free(bcc);
	g_free(subj);
	if (nobody) {
		message_dialog(GTK_WINDOW(c->win), GTK_MESSAGE_INFO, "This message has no recipients.", "Type an address in To, Cc or Bcc.");
		return;
	}
	if (nosubj) {
		GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(c->win), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
						      "This message has no subject.");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "Do you want to send it anyway?");
		gtk_dialog_add_buttons(GTK_DIALOG(d), "Don’t Send", GTK_RESPONSE_CANCEL, "Send", GTK_RESPONSE_OK, NULL);
		int r = gtk_dialog_run(GTK_DIALOG(d));
		gtk_widget_destroy(d);
		if (r != GTK_RESPONSE_OK)
			return;
	}
	if (attachments_size(c) > 20 * 1000 * 1000) {
		GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(c->win), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
						      "The attachments are bigger than 20 MB.");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "Many mail servers won’t take a message this big.");
		gtk_dialog_add_buttons(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL, "Send Anyway", GTK_RESPONSE_OK, NULL);
		int r = gtk_dialog_run(GTK_DIALOG(d));
		gtk_widget_destroy(d);
		if (r != GTK_RESPONSE_OK)
			return;
	}
	if (!c->msgid)
		c->msgid = new_message_id(a->email);
	Outgoing *o = outgoing(c, FALSE);
	GError *e = NULL;
	GBytes *msg = build_message(o, &e);
	o->include_bcc = TRUE;
	GBytes *copy = msg ? build_message(o, NULL) : NULL;
	if (!msg) {
		message_dialog(GTK_WINDOW(c->win), GTK_MESSAGE_WARNING, "The message can’t be sent.", e->message);
		g_error_free(e);
		outgoing_free(o);
		return;
	}
	/* everyone it goes to: To, Cc and Bcc */
	GPtrArray *rcpts = g_ptr_array_new_with_free_func(g_free);
	const char *lists[] = {o->to, o->cc, o->bcc};
	for (int i = 0; i < 3; i++) {
		GPtrArray *l = addr_parse(lists[i]);
		for (guint k = 0; k < l->len; k++)
			g_ptr_array_add(rcpts, g_strdup(((Addr *)l->pdata[k])->addr));
		addr_list_free(l);
	}
	Sending *s = g_new0(Sending, 1);
	s->c = c;
	s->copy = copy;
	s->acct = g_strdup(a->id);
	c->sending = TRUE;
	gtk_window_set_title(GTK_WINDOW(c->win), "Sending…");
	gtk_widget_set_sensitive(c->win, FALSE);
	sync_send(a, rcpts, msg, on_sent, s);
	g_ptr_array_free(rcpts, TRUE);
	g_bytes_unref(msg);
	outgoing_free(o);
}

/* ---- Closing ---- */

static gboolean has_content(Compose *c)
{
	/* anything beyond the signature Mail put in */
	char *b = body_text(c), *s = entry_text(c->subject), *t = entry_text(c->to);
	char *sig = signature_block(chosen_account(c));
	char *rest = *sig && g_str_has_suffix(b, sig) ? g_strndup(b, strlen(b) - strlen(sig)) : g_strdup(b);
	gboolean any = !blank(rest) || *s || *t || c->attach->len;
	g_free(rest);
	g_free(sig);
	g_free(b);
	g_free(s);
	g_free(t);
	return any;
}

static gboolean on_delete(GtkWidget *w, GdkEvent *ev, Compose *c)
{
	(void)w;
	(void)ev;
	if (c->sending)
		return TRUE;
	if (c->closing || !c->dirty || !has_content(c)) {
		if (c->dirty && c->draft_uid && !has_content(c))
			delete_draft(c);
		return FALSE;
	}
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(c->win), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
					      "Do you want to save this message as a draft?");
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "Drafts are kept in the Drafts mailbox on your mail server.");
	gtk_dialog_add_buttons(GTK_DIALOG(d), c->draft_uid ? "Delete Draft" : "Don’t Save", GTK_RESPONSE_REJECT, "Cancel",
			       GTK_RESPONSE_CANCEL, "Save", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	if (r == GTK_RESPONSE_CANCEL || r == GTK_RESPONSE_DELETE_EVENT)
		return TRUE;
	if (r == GTK_RESPONSE_ACCEPT)
		save_draft(c);
	else
		delete_draft(c);
	c->closing = TRUE;
	return FALSE;
}

static void on_destroy(GtkWidget *w, Compose *c)
{
	(void)w;
	composes = g_list_remove(composes, c);
	if (c->autosave)
		g_source_remove(c->autosave);
	g_ptr_array_free(c->attach, TRUE);
	g_free(c->in_reply_to);
	g_free(c->references);
	g_free(c->msgid);
	g_free(c->draft_acct);
	g_free(c);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Compose *c)
{
	(void)w;
	guint mods = e->state & gtk_accelerator_get_default_mod_mask();
	guint k = gdk_keyval_to_lower(e->keyval);
	if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && k == GDK_KEY_d) {
		on_send(c);
		return TRUE;
	}
	if (mods == GDK_CONTROL_MASK && (k == GDK_KEY_Return || k == GDK_KEY_KP_Enter)) {
		on_send(c);
		return TRUE;
	}
	if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && k == GDK_KEY_a) {
		on_attach(c);
		return TRUE;
	}
	if (mods == GDK_CONTROL_MASK && k == GDK_KEY_s) {
		save_draft(c);
		return TRUE;
	}
	if (mods == GDK_CONTROL_MASK && k == GDK_KEY_w) {
		if (!on_delete(c->win, NULL, c))
			compose_destroy(c);
		return TRUE;
	}
	return FALSE;
}

static void on_show_bcc(GtkCheckMenuItem *m, Compose *c)
{
	gtk_widget_set_visible(c->bcc_row, gtk_check_menu_item_get_active(m));
}

static void on_fields(GtkButton *b, Compose *c)
{
	GtkWidget *m = gtk_menu_new();
	GtkWidget *it = gtk_check_menu_item_new_with_label("Bcc Address Field");
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(it), gtk_widget_get_visible(c->bcc_row));
	g_signal_connect(it, "toggled", G_CALLBACK(on_show_bcc), c);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	gtk_widget_show_all(m);
	gtk_menu_popup_at_widget(GTK_MENU(m), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

/* ---- The window ---- */

static GtkWidget *field(Compose *c, GtkWidget *box, const char *label, GtkWidget *control)
{
	(void)c;
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(row, "field");
	GtkWidget *l = gtk_label_new(label);
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	gtk_widget_set_size_request(l, 74, -1);
	add_class(l, "field-label");
	gtk_box_pack_start(GTK_BOX(row), l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), control, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
	return row;
}

static void on_from_changed(GtkComboBox *cb, Compose *c)
{
	(void)cb;
	changed(c);
}

static void act_send(GSimpleAction *a, GVariant *v, gpointer c) { (void)a; (void)v; on_send(c); }
static void act_attach(GSimpleAction *a, GVariant *v, gpointer c) { (void)a; (void)v; on_attach(c); }
static void act_save_draft(GSimpleAction *a, GVariant *v, gpointer c) { (void)a; (void)v; save_draft(c); }

/* Close, as Command-W: it asks about the draft first */
static void act_close(GSimpleAction *a, GVariant *v, gpointer data)
{
	(void)a;
	(void)v;
	Compose *c = data;
	if (!on_delete(c->win, NULL, c))
		compose_destroy(c);
}

static Compose *compose_window(Account *a)
{
	Compose *c = g_new0(Compose, 1);
	c->attach = g_ptr_array_new_with_free_func((GDestroyNotify)attach_free);
	c->win = gtk_application_window_new(app);
	/* the menu bar's Send, Attach Files…, Save and Close are this window's (win.*) */
	const GActionEntry actions[] = {
		{"send", act_send, NULL, NULL, NULL, {0}}, {"attach", act_attach, NULL, NULL, NULL, {0}},
		{"save-draft", act_save_draft, NULL, NULL, NULL, {0}}, {"close", act_close, NULL, NULL, NULL, {0}},
	};
	g_action_map_add_action_entries(G_ACTION_MAP(c->win), actions, G_N_ELEMENTS(actions), c);
	add_class(c->win, "g4mail-aux");
	add_class(c->win, "g4mail");
	gtk_window_set_default_size(GTK_WINDOW(c->win), 660, 540);
	gtk_window_set_title(GTK_WINDOW(c->win), "New Message");
	GtkWidget *vb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(c->win), vb);

	/* The toolbar, the window's lights at its left (no title row: g4frame.h): Send and the
	 * header fields; Attach, Emoji and a picture. */
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	add_class(bar, "g4-toolbar");
	gtk_box_pack_start(GTK_BOX(vb), bar, FALSE, FALSE, 0);
	GtkWidget *lights = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_size_request(lights, 74 - 8, -1);     /* (the lights' room: g4frame.h) */
	gtk_box_pack_start(GTK_BOX(bar), lights, FALSE, FALSE, 0);
	c->send_btn = icon_button(IC_SEND, "Send (Ctrl-Shift-D)");
	gtk_widget_set_valign(c->send_btn, GTK_ALIGN_CENTER);
	g_signal_connect_swapped(c->send_btn, "clicked", G_CALLBACK(on_send), c);
	gtk_box_pack_start(GTK_BOX(bar), c->send_btn, FALSE, FALSE, 0);
	GtkWidget *fields_btn = gtk_button_new();
	GtkWidget *fb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
	gtk_box_pack_start(GTK_BOX(fb), icon_widget(IC_HEADER, 18), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(fb), icon_widget(IC_CHEVRON, 9), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(fields_btn), fb);
	gtk_widget_set_tooltip_text(fields_btn, "Header fields");
	gtk_widget_set_can_focus(fields_btn, FALSE);
	gtk_widget_set_valign(fields_btn, GTK_ALIGN_CENTER);
	g_signal_connect(fields_btn, "clicked", G_CALLBACK(on_fields), c);
	gtk_box_pack_start(GTK_BOX(bar), fields_btn, FALSE, FALSE, 0);
	GtkWidget *photo = icon_button(IC_PHOTO, "Attach pictures");
	g_signal_connect_swapped(photo, "clicked", G_CALLBACK(on_attach_pictures), c);
	GtkWidget *emoji = icon_button(IC_EMOJI, "Emoji");
	g_signal_connect_swapped(emoji, "clicked", G_CALLBACK(on_emoji), c);
	GtkWidget *att = icon_button(IC_ATTACH, "Attach files (Ctrl-Shift-A)");
	g_signal_connect_swapped(att, "clicked", G_CALLBACK(on_attach), c);
	GtkWidget *right[] = {photo, emoji, att};
	for (guint i = 0; i < G_N_ELEMENTS(right); i++) {
		gtk_widget_set_valign(right[i], GTK_ALIGN_CENTER);
		gtk_box_pack_end(GTK_BOX(bar), right[i], FALSE, FALSE, 0);
	}
	window_dress_compose(GTK_WINDOW(c->win), bar);

	GtkWidget *fields = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(fields, "fields");
	gtk_box_pack_start(GTK_BOX(vb), fields, FALSE, FALSE, 0);
	c->to = gtk_entry_new();
	c->cc = gtk_entry_new();
	c->bcc = gtk_entry_new();
	c->subject = gtk_entry_new();
	field(c, fields, "To:", c->to);
	field(c, fields, "Cc:", c->cc);
	c->bcc_row = field(c, fields, "Bcc:", c->bcc);
	field(c, fields, "Subject:", c->subject);
	c->from = gtk_combo_box_text_new();
	for (guint i = 0; i < accounts->len; i++) {
		Account *ac = accounts->pdata[i];
		char *t = ac->name && *ac->name ? g_strdup_printf("%s – %s", ac->name, ac->email) : g_strdup(ac->email);
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c->from), ac->id, t);
		g_free(t);
	}
	if (a)
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(c->from), a->id);
	else
		gtk_combo_box_set_active(GTK_COMBO_BOX(c->from), 0);
	g_signal_connect(c->from, "changed", G_CALLBACK(on_from_changed), c);
	c->from_row = field(c, fields, "From:", c->from);
	gtk_widget_set_margin_end(c->from, 8);
	GtkWidget *entries[] = {c->to, c->cc, c->bcc};
	for (int i = 0; i < 3; i++)
		complete_addresses(entries[i]);
	GtkWidget *ents[] = {c->to, c->cc, c->bcc, c->subject};
	for (int i = 0; i < 4; i++)
		g_signal_connect_swapped(ents[i], "changed", G_CALLBACK(changed), c);
	g_signal_connect_swapped(c->subject, "changed", G_CALLBACK(set_title), c);

	c->body = gtk_text_view_new();
	add_class(c->body, "compose");
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(c->body), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(c->body), 18);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(c->body), 18);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(c->body), 14);
	gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(c->body), 14);
	c->buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(c->body));
	g_signal_connect_swapped(c->buf, "changed", G_CALLBACK(changed), c);
	GtkWidget *sc = gtk_scrolled_window_new(NULL, NULL);
	add_class(sc, "compose-body");
	gtk_container_add(GTK_CONTAINER(sc), c->body);
	gtk_box_pack_start(GTK_BOX(vb), sc, TRUE, TRUE, 0);
	c->attach_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(c->attach_wrap, "fields");
	c->attach_flow = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(c->attach_flow), GTK_SELECTION_NONE);
	gtk_container_set_border_width(GTK_CONTAINER(c->attach_flow), 6);
	gtk_box_pack_start(GTK_BOX(c->attach_wrap), c->attach_flow, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(vb), c->attach_wrap, FALSE, FALSE, 0);

	static const GtkTargetEntry uris[] = {{(char *)"text/uri-list", 0, 0}};
	gtk_drag_dest_set(c->win, GTK_DEST_DEFAULT_ALL, uris, 1, GDK_ACTION_COPY);
	g_signal_connect(c->win, "drag-data-received", G_CALLBACK(on_drop), c);
	g_signal_connect(c->win, "delete-event", G_CALLBACK(on_delete), c);
	g_signal_connect(c->win, "destroy", G_CALLBACK(on_destroy), c);
	g_signal_connect(c->win, "key-press-event", G_CALLBACK(on_key), c);
	composes = g_list_prepend(composes, c);
	gtk_widget_show_all(c->win);
	gtk_widget_set_visible(c->bcc_row, FALSE);
	gtk_widget_set_visible(c->from_row, accounts->len > 1);
	gtk_widget_set_visible(c->attach_wrap, FALSE);
	return c;
}

static char *signature_block(Account *a)
{
	if (!a || blank(a->signature))
		return g_strdup("");
	return g_strdup_printf("\n\n-- \n%s", a->signature);
}

static void set_body(Compose *c, const char *text, int cursor)
{
	gtk_text_buffer_set_text(c->buf, text, -1);
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_offset(c->buf, &it, cursor);
	gtk_text_buffer_place_cursor(c->buf, &it);
	c->dirty = FALSE;
	if (c->autosave) {
		g_source_remove(c->autosave);
		c->autosave = 0;
	}
}

/* mailto:a@b,c@d?subject=..&cc=..&bcc=..&body=.. (RFC 6068), percent-encoded */
static void fill_mailto(Compose *c, const char *uri)
{
	const char *p = uri + 7;
	const char *q = strchr(p, '?');
	char *to_raw = q ? g_strndup(p, q - p) : g_strdup(p);
	char *to = g_uri_unescape_string(to_raw, NULL);
	GString *tos = g_string_new(to ? to : "");
	char *cc = NULL, *bcc = NULL, *subject = NULL, *body = NULL;
	if (q) {
		gchar **pairs = g_strsplit(q + 1, "&", -1);
		for (int i = 0; pairs[i]; i++) {
			char *eq = strchr(pairs[i], '=');
			if (!eq)
				continue;
			*eq = 0;
			char *v = g_uri_unescape_string(eq + 1, NULL);
			if (!v)
				continue;
			const char *k = pairs[i];
			if (!g_ascii_strcasecmp(k, "to"))
				g_string_append_printf(tos, "%s%s", tos->len ? ", " : "", v), g_free(v);
			else if (!g_ascii_strcasecmp(k, "cc"))
				g_free(cc), cc = v;
			else if (!g_ascii_strcasecmp(k, "bcc"))
				g_free(bcc), bcc = v;
			else if (!g_ascii_strcasecmp(k, "subject"))
				g_free(subject), subject = v;
			else if (!g_ascii_strcasecmp(k, "body"))
				g_free(body), body = v;
			else
				g_free(v);   /* (attach= and the like: never) */
		}
		g_strfreev(pairs);
	}
	gtk_entry_set_text(GTK_ENTRY(c->to), tos->str);
	if (cc)
		gtk_entry_set_text(GTK_ENTRY(c->cc), cc);
	if (bcc) {
		gtk_entry_set_text(GTK_ENTRY(c->bcc), bcc);
		gtk_widget_show(c->bcc_row);
	}
	if (subject)
		gtk_entry_set_text(GTK_ENTRY(c->subject), subject);
	if (body) {
		char *sig = signature_block(chosen_account(c));
		char *t = g_strconcat(body, sig, NULL);
		set_body(c, t, 0);
		g_free(t);
		g_free(sig);
	}
	g_string_free(tos, TRUE);
	g_free(to_raw);
	g_free(to);
	g_free(cc);
	g_free(bcc);
	g_free(subject);
	g_free(body);
}

void compose_new(Account *a, const char *mailto, char **attach)
{
	Compose *c = compose_window(a);
	c->kind = C_NEW;
	char *sig = signature_block(chosen_account(c));
	set_body(c, sig, 0);
	g_free(sig);
	if (mailto)
		fill_mailto(c, mailto);
	for (int i = 0; attach && attach[i]; i++)
		add_file(c, attach[i]);
	refresh_attachments(c);
	c->dirty = FALSE;
	set_title(c);
	gtk_widget_grab_focus(c->to);
	gtk_window_present(GTK_WINDOW(c->win));
}

static char *quote(const char *text)
{
	GString *o = g_string_new(NULL);
	gchar **lines = g_strsplit(text ? text : "", "\n", -1);
	int n = g_strv_length(lines);
	while (n > 0 && blank(lines[n - 1]))
		n--;
	for (int i = 0; i < n; i++)
		g_string_append_printf(o, "%s%s\n", lines[i][0] == '>' ? ">" : "> ", lines[i]);
	g_strfreev(lines);
	return g_string_free(o, FALSE);
}

static char *message_text(Message *m)
{
	gboolean html;
	const Part *p = mime_best_text(m, FALSE, &html);
	if (!p)
		return g_strdup("");
	char *t = mime_part_text(p);
	if (html) {
		char *x = html_to_text(t, strlen(t));
		g_free(t);
		t = x;
	}
	return t;
}

static gboolean is_me(const char *addr, Account *a)
{
	for (guint i = 0; i < accounts->len; i++)
		if (!g_ascii_strcasecmp(addr, ((Account *)accounts->pdata[i])->email))
			return TRUE;
	return a && !g_ascii_strcasecmp(addr, a->email);
}

/* An address list without me, or anyone already in `skip` (addresses, owned). */
static char *others(const char *list, Account *a, GPtrArray *skip)
{
	GPtrArray *l = addr_parse(list);
	GPtrArray *keep = g_ptr_array_new();
	for (guint i = 0; i < l->len; i++) {
		Addr *x = l->pdata[i];
		gboolean dup = is_me(x->addr, a);
		for (guint k = 0; k < skip->len && !dup; k++)
			dup = !g_ascii_strcasecmp(x->addr, skip->pdata[k]);
		if (!dup) {
			g_ptr_array_add(keep, x);
			g_ptr_array_add(skip, g_strdup(x->addr));
		}
	}
	char *s = addr_list_format(keep);
	g_ptr_array_free(keep, TRUE);
	addr_list_free(l);
	return s;
}

static char *prefixed(const char *prefix, const char *subject)
{
	const char *s = subject ? subject : "";
	if (str_ncase_has_prefix(s, prefix))
		return g_strdup(s);
	return g_strdup_printf("%s %s", prefix, s);
}

void compose_from(ComposeKind kind, gint64 id, Message *m)
{
	Msg *row = store_msg(ui_db, id);
	Folder *f = row ? store_folder(ui_db, row->folder) : NULL;
	Account *a = f ? account_by_id(f->account) : window_current_account();
	Compose *c = compose_window(a);
	c->kind = kind;
	c->orig_msg = kind == C_DRAFT ? 0 : id;
	char *text = message_text(m);
	char *sig = signature_block(a);
	if (kind == C_DRAFT) {
		gtk_entry_set_text(GTK_ENTRY(c->to), m->to ? m->to : "");
		gtk_entry_set_text(GTK_ENTRY(c->cc), m->cc ? m->cc : "");
		char *bcc = mime_header_decoded(m->root->head, m->root->head_len, "Bcc");
		if (bcc && *bcc) {
			gtk_entry_set_text(GTK_ENTRY(c->bcc), bcc);
			gtk_widget_show(c->bcc_row);
		}
		g_free(bcc);
		gtk_entry_set_text(GTK_ENTRY(c->subject), m->subject ? m->subject : "");
		c->in_reply_to = g_strdup(m->in_reply_to);
		c->references = g_strdup(m->refs);
		c->msgid = g_strdup(m->msgid);
		set_body(c, text, 0);
		c->draft_uid = row ? row->uid : 0;
		c->draft_folder = row ? row->folder : 0;
		c->draft_acct = g_strdup(a ? a->id : NULL);
	} else {
		/* "On 15 December 2026 at 7:30 am, Mere Ngata <mere@example.org> wrote:" */
		char *when = fmt_long_date(m->date ? m->date : row ? row->date : 0);
		char *who = m->from && *m->from ? g_strdup(m->from) : g_strdup("someone");
		GString *body = g_string_new(NULL);
		g_string_append(body, sig);
		int cursor = 0;
		if (kind == C_FORWARD) {
			g_string_append_printf(body, "\n\nBegin forwarded message:\n\nFrom: %s\nSubject: %s\nDate: %s\n", who,
					       m->subject ? m->subject : "", when);
			if (m->to && *m->to)
				g_string_append_printf(body, "To: %s\n", m->to);
			if (m->cc && *m->cc)
				g_string_append_printf(body, "Cc: %s\n", m->cc);
			g_string_append_printf(body, "\n%s\n", text);
			char *s = prefixed("Fwd:", m->subject);
			gtk_entry_set_text(GTK_ENTRY(c->subject), s);
			g_free(s);
			/* the original's attachments go too */
			GPtrArray *att = g_ptr_array_new();
			mime_attachments(m, att);
			for (guint i = 0; i < att->len; i++) {
				const Part *p = att->pdata[i];
				Attach *x = g_new0(Attach, 1);
				x->data = !strcmp(p->type, "message") ? g_bytes_new(p->body, p->body_len) : mime_decode_body(p);
				x->name = g_strdup(p->filename ? p->filename : !strcmp(p->type, "message") ? "Message.eml" : "Attachment");
				x->type = g_strdup_printf("%s/%s", p->type, p->subtype);
				g_ptr_array_add(c->attach, x);
			}
			g_ptr_array_free(att, TRUE);
			refresh_attachments(c);
		} else {
			if (setting_bool("quote", TRUE)) {
				char *q = quote(text);
				g_string_append_printf(body, "\n\nOn %s, %s wrote:\n\n%s", when, who, q);
				g_free(q);
			}
			const char *reply_to = m->reply_to && *m->reply_to ? m->reply_to : m->from;
			GPtrArray *skip = g_ptr_array_new_with_free_func(g_free);
			char *to = others(reply_to, NULL, skip);
			/* replying to my own message (from Sent): to the people it went to */
			if (!*to) {
				g_free(to);
				to = others(m->to, a, skip);
			}
			if (kind == C_REPLY_ALL) {
				char *more = others(m->to, a, skip);
				if (*more) {
					char *all = *to ? g_strdup_printf("%s, %s", to, more) : g_strdup(more);
					g_free(to);
					to = all;
				}
				g_free(more);
				char *cc = others(m->cc, a, skip);
				gtk_entry_set_text(GTK_ENTRY(c->cc), cc);
				g_free(cc);
			}
			g_ptr_array_free(skip, TRUE);
			gtk_entry_set_text(GTK_ENTRY(c->to), to);
			g_free(to);
			char *s = prefixed("Re:", m->subject);
			gtk_entry_set_text(GTK_ENTRY(c->subject), s);
			g_free(s);
			c->in_reply_to = g_strdup(m->msgid);
			c->references = m->refs && *m->refs ? g_strdup_printf("%s %s", m->refs, m->msgid ? m->msgid : "")
							     : g_strdup(m->msgid);
		}
		set_body(c, body->str, cursor);
		g_string_free(body, TRUE);
		g_free(when);
		g_free(who);
	}
	g_free(text);
	g_free(sig);
	folder_free(f);
	msg_free(row);
	set_title(c);
	c->dirty = FALSE;
	gtk_widget_grab_focus(kind == C_FORWARD || !*gtk_entry_get_text(GTK_ENTRY(c->to)) ? c->to : c->body);
	gtk_window_present(GTK_WINDOW(c->win));
}
