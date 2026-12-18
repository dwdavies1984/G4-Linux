/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Each account's workers. The window never waits on the network: it asks, and the
 * answers come back as events on the main loop (ui_event in window.c).
 *
 *   the worker   one IMAP connection, doing one job at a time from a queue: the
 *                folder list, bringing a folder up to date, a message's text, flags,
 *                moves, saving drafts, searching on the server. A message someone
 *                wants to read goes to the front of the queue.
 *   the idler    a second connection that waits in IDLE on the Inbox, and asks the
 *                worker to look when something arrives (or, on a server without
 *                IDLE, asks every few minutes).
 *   sending      each message in a thread of its own, so a big attachment going out
 *                doesn't hold up reading.
 *
 * A big folder is brought in newest first, 400 headers at a time, so the list fills
 * from the top while the rest comes in behind; after that only what changed is
 * fetched (with CONDSTORE, only the flags that changed). */
#include "mail.h"
#include <stdarg.h>

#define BATCH 400
#define PREVIEW_UPTO 2000       /* previews for the newest messages of a big folder */
#define PREVIEW_BYTES 900

typedef enum { J_FOLDERS, J_SYNC, J_MORE, J_BODY, J_FLAGS, J_MOVE, J_DELETE, J_APPEND, J_SEARCH, J_STOP } JobKind;

typedef struct {
	JobKind kind;
	gint64 folder, msg, dest;
	GArray *uids;
	gboolean add, full, forever;
	int flags, role, tries;
	GBytes *bytes;
	guint32 replaces;
	char *text;
	guint serial;
	JobDone done;
	gpointer user;
} Job;

typedef struct Worker {
	Account *a;              /* the settings, copied: ours alone */
	GThread *thread, *idler;
	GAsyncQueue *q;
	GMutex lock;
	Imap *im, *idle_im;      /* (pointers guarded by lock, for waking) */
	gint stop;
	gint64 open_folder;      /* the folder the window shows (under lock) */
	GHashTable *queued;      /* folder ids with a sync waiting (under lock) */
	GHashTable *more;        /* folder id -> GArray of UIDs still to fetch (worker only) */
	gboolean blocked;        /* a certificate or password problem: wait to be restarted */
	gboolean announced;      /* EV_ONLINE sent for this connection */
	gboolean inbox_ready;    /* the Inbox was synced once: what comes after is new mail */
	int backoff;
	gboolean idle_works;
} Worker;

static void job_free(Job *j)
{
	if (!j)
		return;
	if (j->uids)
		g_array_unref(j->uids);
	if (j->bytes)
		g_bytes_unref(j->bytes);
	g_free(j->text);
	g_free(j);
}

void event_free(Event *e)
{
	if (!e)
		return;
	g_free(e->acct);
	if (e->bytes)
		g_bytes_unref(e->bytes);
	if (e->ids)
		g_array_unref(e->ids);
	g_free(e->text);
	cert_info_free(e->cert);
	g_free(e);
}

typedef struct {
	Event *e;
	JobDone done;
	gpointer user;
} Posted;

static gboolean dispatch(gpointer p)
{
	Posted *ps = p;
	if (ps->done)
		ps->done(ps->e, ps->user);
	else
		ui_event(ps->e);
	event_free(ps->e);
	g_free(ps);
	return G_SOURCE_REMOVE;
}

static void post_to(Event *e, JobDone done, gpointer user)
{
	Posted *ps = g_new0(Posted, 1);
	ps->e = e;
	ps->done = done;
	ps->user = user;
	g_main_context_invoke(NULL, dispatch, ps);
}

static Event *ev(Worker *w, EventKind k)
{
	Event *e = g_new0(Event, 1);
	e->kind = k;
	e->acct = g_strdup(w->a->id);
	return e;
}

static void post(Event *e)
{
	post_to(e, NULL, NULL);
}

static void status(Worker *w, int code, const char *fmt, ...) G_GNUC_PRINTF(3, 4);
static void status(Worker *w, int code, const char *fmt, ...)
{
	Event *e = ev(w, code ? EV_ERROR : EV_STATUS);
	va_list ap;
	va_start(ap, fmt);
	e->text = fmt ? g_strdup_vprintf(fmt, ap) : NULL;
	va_end(ap);
	e->code = code;
	post(e);
}

static gboolean stopping(Worker *w)
{
	return g_atomic_int_get(&w->stop);
}

/* ---- The queue ---- */

static void push(Worker *w, Job *j, gboolean front)
{
	if (front)
		g_async_queue_push_front(w->q, j);
	else
		g_async_queue_push(w->q, j);
}

static void push_sync(Worker *w, gint64 folder, gboolean full)
{
	if (!folder)
		return;
	g_mutex_lock(&w->lock);
	gboolean already = g_hash_table_contains(w->queued, &folder);
	if (!already) {
		gint64 *k = g_new(gint64, 1);
		*k = folder;
		g_hash_table_add(w->queued, k);
	}
	g_mutex_unlock(&w->lock);
	if (already && !full)
		return;
	Job *j = g_new0(Job, 1);
	j->kind = J_SYNC;
	j->folder = folder;
	j->full = full;
	push(w, j, FALSE);
}

/* ---- Connecting ---- */

static void drop(Worker *w)
{
	g_mutex_lock(&w->lock);
	Imap *im = w->im;
	w->im = NULL;
	g_mutex_unlock(&w->lock);
	imap_close(im);
	w->announced = FALSE;
}

static gboolean is_net(GError *e)
{
	return e && e->domain == MAIL_ERROR &&
	       (e->code == MAIL_ERR_NET || e->code == MAIL_ERR_TIMEOUT || e->code == MAIL_ERR_TLS);
}

static Imap *open_imap(Worker *w, GError **err)
{
	char *pass = secret_lookup(w->a->id);
	Imap *im = imap_connect(w->a->imap_host, w->a->imap_port, w->a->imap_sec == SEC_TLS,
				w->a->imap_user && *w->a->imap_user ? w->a->imap_user : w->a->email, pass, err);
	wipe_free(pass);
	return im;
}

/* The worker's connection, made if need be. FALSE: none, and the problem reported. */
static gboolean ensure(Worker *w)
{
	if (w->im)
		return TRUE;
	if (w->blocked)
		return FALSE;
	GError *e = NULL;
	status(w, 0, "Connecting to %s…", w->a->imap_host);
	Imap *im = open_imap(w, &e);
	if (!im) {
		if (e->code == MAIL_ERR_CERT) {
			Event *x = ev(w, EV_CERT);
			x->cert = conn_take_cert_problem();
			x->text = g_strdup(e->message);
			post(x);
			w->blocked = TRUE;
		} else if (e->code == MAIL_ERR_AUTH || e->code == MAIL_ERR_NO_PASSWORD) {
			status(w, e->code, "%s", e->message);
			w->blocked = TRUE;
		} else if (e->code != MAIL_ERR_CANCELLED) {
			status(w, MAIL_ERR_NET, "%s", e->message);
			w->backoff = w->backoff ? MIN(w->backoff * 2, 300) : 5;
		}
		g_error_free(e);
		return FALSE;
	}
	g_mutex_lock(&w->lock);
	w->im = im;
	g_mutex_unlock(&w->lock);
	w->backoff = 0;
	if (!w->announced) {
		Event *x = ev(w, EV_ONLINE);
		x->text = g_strdup(imap_tls_summary(im));
		post(x);
		w->announced = TRUE;
	}
	return TRUE;
}

static gboolean select_folder(Worker *w, Folder *f, ImapSelected *sel, GError **err)
{
	if (!sel && imap_selected(w->im) && !strcmp(imap_selected(w->im), f->path))
		return TRUE;
	ImapSelected tmp;
	return imap_select(w->im, f->path, FALSE, sel ? sel : &tmp, err);
}

/* ---- Previews: the first bytes of each message's text, decoded ---- */

static char *preview_from(GBytes *b, const char *enc, const char *charset, gboolean html)
{
	gsize n;
	const char *d = g_bytes_get_data(b, &n);
	GBytes *dec;
	if (enc && !strcmp(enc, "base64")) {
		/* whole groups of four only: the rest was cut off mid-group */
		GString *clean = g_string_new(NULL);
		for (gsize i = 0; i < n; i++)
			if (g_ascii_isalnum(d[i]) || d[i] == '+' || d[i] == '/' || d[i] == '=')
				g_string_append_c(clean, d[i]);
		g_string_truncate(clean, clean->len & ~(gsize)3);
		dec = b64_decode(clean->str, clean->len);
		g_string_free(clean, TRUE);
	} else if (enc && !strcmp(enc, "quoted-printable")) {
		dec = qp_decode(d, n, FALSE);
	} else {
		dec = g_bytes_ref(b);
	}
	gsize dn;
	const char *dd = g_bytes_get_data(dec, &dn);
	/* a multibyte character cut in half at the end is dropped by the converter's fallback */
	char *text = charset_to_utf8(dd ? dd : "", dn, charset);
	g_bytes_unref(dec);
	if (html) {
		char *t = html_to_text(text, strlen(text));
		g_free(text);
		text = t;
	}
	char *p = make_preview(text, 220);
	g_free(text);
	return p;
}

static void fetch_previews(Worker *w, gint64 folder, GPtrArray *hs)
{
	/* one FETCH per part number: most messages share "1" or "1.1" */
	GHashTable *groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_array_unref);
	for (guint i = 0; i < hs->len; i++) {
		ImapHeader *h = hs->pdata[i];
		if (h->preview || !h->text_section)
			continue;
		GArray *a = g_hash_table_lookup(groups, h->text_section);
		if (!a) {
			a = g_array_new(FALSE, FALSE, sizeof(guint32));
			g_hash_table_insert(groups, g_strdup(h->text_section), a);
		}
		g_array_append_val(a, h->uid);
	}
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, groups);
	GHashTable *got = g_hash_table_new_full(NULL, NULL, NULL, (GDestroyNotify)g_bytes_unref);
	while (g_hash_table_iter_next(&it, &k, &v) && !stopping(w)) {
		GArray *a = v;
		char *set = uidset_from_array((guint32 *)a->data, a->len);
		GError *e = NULL;
		if (!imap_fetch_partial(w->im, set, k, PREVIEW_BYTES, got, &e)) {
			g_free(set);
			if (is_net(e))
				drop(w);
			g_error_free(e);
			break;
		}
		g_free(set);
	}
	g_hash_table_unref(groups);
	if (g_hash_table_size(got)) {
		sqlite3 *db = store_open();
		store_begin(db);
		for (guint i = 0; i < hs->len; i++) {
			ImapHeader *h = hs->pdata[i];
			GBytes *b = g_hash_table_lookup(got, GUINT_TO_POINTER(h->uid));
			if (!b || h->preview)
				continue;
			h->preview = preview_from(b, h->text_encoding, h->text_charset, h->text_html);
			store_set_preview(db, folder, h->uid, h->preview);
		}
		store_commit(db);
		store_close(db);
	}
	g_hash_table_unref(got);
}

/* ---- Jobs ---- */

static void changed(Worker *w, gint64 folder, GArray *new_ids)
{
	Event *e = ev(w, EV_FOLDER_CHANGED);
	e->folder = folder;
	post(e);
	if (new_ids && new_ids->len) {
		Event *n = ev(w, EV_NEW_MAIL);
		n->folder = folder;
		n->ids = g_array_ref(new_ids);
		post(n);
	}
}

static void do_folders(Worker *w, sqlite3 *db)
{
	GPtrArray *list = g_ptr_array_new();
	GError *e = NULL;
	if (!imap_list(w->im, list, &e)) {
		if (is_net(e))
			drop(w);
		status(w, MAIL_ERR_PROTO, "Couldn’t list the mailboxes: %s", e->message);
		g_error_free(e);
		g_ptr_array_free(list, TRUE);
		return;
	}
	/* counts, if LIST didn't bring them: the special folders and the first few others */
	int asked = 0;
	for (guint i = 0; i < list->len && !stopping(w); i++) {
		ImapFolder *f = list->pdata[i];
		if (f->total >= 0 || (f->flags & FOLDER_NOSELECT))
			continue;
		if (!f->role && asked >= 25)
			continue;
		asked++;
		if (!imap_status(w->im, f, &e)) {
			if (is_net(e)) {
				drop(w);
				g_clear_error(&e);
				break;
			}
			g_clear_error(&e);
		}
	}
	store_sync_folders(db, w->a->id, list);
	g_ptr_array_free(list, TRUE);
	post(ev(w, EV_FOLDERS));
	push_sync(w, store_folder_role(db, w->a->id, ROLE_INBOX), FALSE);
	g_mutex_lock(&w->lock);
	gint64 open = w->open_folder;
	g_mutex_unlock(&w->lock);
	push_sync(w, open, FALSE);
}

static GArray *ids_for(sqlite3 *db, gint64 folder, GPtrArray *hs, gboolean unseen_only)
{
	GArray *ids = g_array_new(FALSE, FALSE, sizeof(gint64));
	sqlite3_stmt *s = NULL;
	sqlite3_prepare_v2(db, "SELECT id FROM msgs WHERE folder=? AND uid=?", -1, &s, NULL);
	for (guint i = 0; i < hs->len; i++) {
		ImapHeader *h = hs->pdata[i];
		if (unseen_only && (h->flags & (F_SEEN | F_DELETED)))
			continue;
		sqlite3_reset(s);
		sqlite3_bind_int64(s, 1, folder);
		sqlite3_bind_int64(s, 2, h->uid);
		if (sqlite3_step(s) == SQLITE_ROW) {
			gint64 id = sqlite3_column_int64(s, 0);
			g_array_append_val(ids, id);
		}
	}
	sqlite3_finalize(s);
	return ids;
}

/* Fetch these UIDs' headers (and previews), store them. */
static gboolean fetch_some(Worker *w, sqlite3 *db, gint64 folder, const guint32 *uids, guint n, gboolean previews,
			   GPtrArray **out)
{
	char *set = uidset_from_array(uids, n);
	GPtrArray *hs = g_ptr_array_new_with_free_func((GDestroyNotify)imap_header_free);
	GError *e = NULL;
	/* a server's own previews (PREVIEW) cost nothing: always asked for; the limit is
	 * for fetching the start of each message where there are none */
	gboolean ok = imap_fetch_headers(w->im, set, TRUE, hs, &e);
	g_free(set);
	if (!ok) {
		if (is_net(e))
			drop(w);
		else
			status(w, MAIL_ERR_PROTO, "Couldn’t read the messages: %s", e->message);
		g_error_free(e);
		g_ptr_array_free(hs, TRUE);
		return FALSE;
	}
	store_add_headers(db, folder, hs);
	if (previews && w->im)
		fetch_previews(w, folder, hs);
	if (out)
		*out = hs;
	else
		g_ptr_array_free(hs, TRUE);
	return TRUE;
}

static void queue_more(Worker *w, gint64 folder, GArray *missing)
{
	if (!missing->len) {
		g_array_unref(missing);
		return;
	}
	gboolean running = g_hash_table_contains(w->more, &folder);
	gint64 *k = g_new(gint64, 1);
	*k = folder;
	g_hash_table_replace(w->more, k, missing);
	if (running)
		return;   /* its J_MORE carries on with the new list */
	Job *j = g_new0(Job, 1);
	j->kind = J_MORE;
	j->folder = folder;
	push(w, j, FALSE);
}

static void do_more(Worker *w, sqlite3 *db, gint64 folder)
{
	GArray *missing = g_hash_table_lookup(w->more, &folder);
	if (!missing || !missing->len)
		return;
	Folder *f = store_folder(db, folder);
	GError *e = NULL;
	if (!f || !select_folder(w, f, NULL, &e)) {
		if (e && is_net(e))
			drop(w);
		g_clear_error(&e);
		folder_free(f);
		return;
	}
	guint take = MIN(missing->len, BATCH);
	guint from = missing->len - take;
	gboolean previews = (f->total - (int)missing->len) < PREVIEW_UPTO;
	if (fetch_some(w, db, folder, &g_array_index(missing, guint32, from), take, previews, NULL)) {
		g_array_set_size(missing, from);
		store_folder_recount(db, folder);
		changed(w, folder, NULL);
		if (missing->len) {
			Job *j = g_new0(Job, 1);
			j->kind = J_MORE;
			j->folder = folder;
			push(w, j, FALSE);
		} else {
			g_hash_table_remove(w->more, &folder);
		}
	}
	folder_free(f);
}

static void do_sync(Worker *w, sqlite3 *db, gint64 folder, gboolean full)
{
	g_mutex_lock(&w->lock);
	g_hash_table_remove(w->queued, &folder);
	g_mutex_unlock(&w->lock);
	Folder *f = store_folder(db, folder);
	if (!f || (f->flags & FOLDER_NOSELECT)) {
		folder_free(f);
		return;
	}
	ImapSelected sel = {0};
	GError *e = NULL;
	if (!imap_select(w->im, f->path, FALSE, &sel, &e)) {
		if (is_net(e))
			drop(w);
		else
			status(w, MAIL_ERR_PROTO, "Couldn’t open %s: %s", f->name, e->message);
		g_error_free(e);
		folder_free(f);
		return;
	}
	if (f->uidvalidity && sel.uidvalidity != f->uidvalidity) {
		/* the server renumbered the folder: what we have means nothing now */
		store_folder_clear(db, folder);
		f->modseq = 0;
		g_hash_table_remove(w->more, &folder);
	}
	GArray *cached = store_uids(db, folder);
	guint32 max = cached->len ? g_array_index(cached, guint32, cached->len - 1) : 0;
	GArray *new_ids = NULL;
	gboolean is_inbox = f->role == ROLE_INBOX;
	gboolean ok = TRUE;

	gboolean filling = g_hash_table_contains(w->more, &folder);   /* a big folder still coming in */
	if (!cached->len || full || sel.exists < cached->len || imap_had_expunge(w->im) ||
	    (!filling && sel.exists > cached->len && sel.uidnext && sel.uidnext <= max + 1)) {
		/* the full list of UIDs: what's gone, and what we haven't got */
		GArray *all = g_array_new(FALSE, FALSE, sizeof(guint32));
		if (sel.exists && !imap_uid_search(w->im, "ALL", all, &e)) {
			if (is_net(e))
				drop(w);
			g_clear_error(&e);
			ok = FALSE;
		}
		if (ok) {
			GArray *gone = g_array_new(FALSE, FALSE, sizeof(guint32));
			GArray *missing = g_array_new(FALSE, FALSE, sizeof(guint32));
			guint i = 0, j = 0;
			while (i < cached->len || j < all->len) {
				guint32 c = i < cached->len ? g_array_index(cached, guint32, i) : G_MAXUINT32;
				guint32 s = j < all->len ? g_array_index(all, guint32, j) : G_MAXUINT32;
				if (c == s)
					i++, j++;
				else if (c < s)
					g_array_append_val(gone, c), i++;
				else
					g_array_append_val(missing, s), j++;
			}
			if (gone->len)
				store_remove_uids(db, folder, (guint32 *)gone->data, gone->len);
			/* the newest now; the rest in batches behind */
			gboolean first_time = !cached->len;
			guint take = MIN(missing->len, BATCH);
			GPtrArray *hs = NULL;
			if (take && fetch_some(w, db, folder, &g_array_index(missing, guint32, missing->len - take), take, TRUE, &hs)) {
				g_array_set_size(missing, missing->len - take);
				if (is_inbox && w->inbox_ready && !first_time)
					new_ids = ids_for(db, folder, hs, TRUE);
				g_ptr_array_free(hs, TRUE);
			}
			if (w->im)
				queue_more(w, folder, missing);
			else
				g_array_unref(missing);
			g_array_unref(gone);
		}
		g_array_unref(all);
	} else if (sel.exists > cached->len || (sel.uidnext && sel.uidnext > max + 1)) {
		/* only what's new */
		GPtrArray *hs = g_ptr_array_new_with_free_func((GDestroyNotify)imap_header_free);
		char *set = g_strdup_printf("%u:*", max + 1);
		if (imap_fetch_headers(w->im, set, TRUE, hs, &e)) {
			/* "N:*" always returns the last message, even if it's older than N */
			for (guint i = hs->len; i-- > 0;)
				if (((ImapHeader *)hs->pdata[i])->uid <= max)
					g_ptr_array_remove_index(hs, i);
			store_add_headers(db, folder, hs);
			if (w->im)
				fetch_previews(w, folder, hs);
			if (is_inbox && w->inbox_ready)
				new_ids = ids_for(db, folder, hs, TRUE);
		} else {
			if (is_net(e))
				drop(w);
			g_clear_error(&e);
			ok = FALSE;
		}
		g_free(set);
		g_ptr_array_free(hs, TRUE);
	}

	/* flags that changed elsewhere (read on the phone, flagged on the web) */
	guint64 modseq = f->modseq;
	if (ok && w->im && cached->len) {
		GArray *uids = g_array_new(FALSE, FALSE, sizeof(guint32)), *flags = g_array_new(FALSE, FALSE, sizeof(int));
		gboolean cond = imap_has(w->im, "CONDSTORE") && f->modseq && sel.modseq;
		gboolean want = cond ? sel.modseq != (guint64)f->modseq : TRUE;
		char *set = NULL;
		if (want && !cond) {
			/* without CONDSTORE: the newest few thousand, which is where changes happen */
			guint from = cached->len > 3000 ? cached->len - 3000 : 0;
			set = g_strdup_printf("%u:*", g_array_index(cached, guint32, from));
		} else if (want) {
			set = g_strdup("1:*");
		}
		if (set && imap_fetch_flags(w->im, set, cond ? f->modseq : 0, uids, flags, &modseq, &e)) {
			store_begin(db);
			for (guint i = 0; i < uids->len; i++)
				store_set_flags_uid(db, folder, g_array_index(uids, guint32, i), g_array_index(flags, int, i));
			store_commit(db);
		} else if (set) {
			if (is_net(e))
				drop(w);
			g_clear_error(&e);
		}
		g_free(set);
		g_array_unref(uids);
		g_array_unref(flags);
	}
	if (sel.modseq)
		modseq = sel.modseq;
	if (ok)
		store_folder_set_state(db, folder, sel.uidvalidity, sel.uidnext, (gint64)modseq);
	store_folder_recount(db, folder);
	if (is_inbox && ok)
		w->inbox_ready = TRUE;
	changed(w, folder, new_ids);
	if (new_ids)
		g_array_unref(new_ids);
	g_array_unref(cached);
	folder_free(f);
}

static void do_body(Worker *w, sqlite3 *db, gint64 msg)
{
	Msg *m = store_msg(db, msg);
	Folder *f = m ? store_folder(db, m->folder) : NULL;
	Event *x = ev(w, EV_BODY);
	x->msg = msg;
	GError *e = NULL;
	if (!m || !f) {
		x->text = g_strdup("The message is no longer here.");
	} else if (select_folder(w, f, NULL, &e)) {
		GBytes *raw = imap_fetch_message(w->im, m->uid, &e);
		if (raw) {
			store_put_body(db, msg, raw);
			x->bytes = raw;
		}
	}
	if (e) {
		if (is_net(e))
			drop(w);
		if (!x->text)
			x->text = g_strdup(e->message);
		g_error_free(e);
	}
	post(x);
	msg_free(m);
	folder_free(f);
}

static gboolean do_change(Worker *w, sqlite3 *db, Job *j)
{
	Folder *f = store_folder(db, j->folder);
	if (!f)
		return TRUE;
	GError *e = NULL;
	char *set = uidset_from_array((guint32 *)j->uids->data, j->uids->len);
	gboolean ok = select_folder(w, f, NULL, &e);
	if (ok) {
		if (j->kind == J_FLAGS) {
			ok = imap_store(w->im, set, j->add, j->flags, &e);
		} else {
			gint64 dest = j->dest;
			if (j->kind == J_DELETE)
				dest = f->role == ROLE_TRASH || j->forever ? 0 : store_folder_role(db, w->a->id, ROLE_TRASH);
			Folder *d = dest ? store_folder(db, dest) : NULL;
			if (d)
				ok = imap_move(w->im, set, d->path, &e);
			else
				ok = imap_expunge_uids(w->im, set, &e);
			if (ok) {
				store_remove_uids(db, j->folder, (guint32 *)j->uids->data, j->uids->len);
				if (d)
					push_sync(w, d->id, FALSE);
			}
			folder_free(d);
		}
	}
	g_free(set);
	gboolean retry = FALSE;
	if (!ok) {
		if (is_net(e)) {
			drop(w);
			retry = TRUE;
		} else {
			status(w, MAIL_ERR_PROTO, "%s couldn’t change the messages: %s", w->a->imap_host, e->message);
			push_sync(w, j->folder, TRUE);
		}
		g_error_free(e);
	}
	store_folder_recount(db, j->folder);
	changed(w, j->folder, NULL);
	folder_free(f);
	return !retry;
}

static gboolean do_append(Worker *w, sqlite3 *db, Job *j)
{
	gint64 dest = store_folder_role(db, w->a->id, j->role);
	Event *x = ev(w, EV_DONE);
	x->tag = j->user;
	GError *e = NULL;
	gboolean retry = FALSE;
	Folder *d = dest ? store_folder(db, dest) : NULL;
	if (!d) {
		x->code = 1;
		x->text = g_strdup(j->role == ROLE_DRAFTS ? "This account has no Drafts mailbox." : "This account has no Sent mailbox.");
	} else {
		guint32 uid = 0;
		if (imap_append(w->im, d->path, j->flags, j->bytes, &uid, &e)) {
			x->uid = uid;
			x->folder = dest;
			if (j->replaces) {
				char *set = g_strdup_printf("%u", j->replaces);
				if (select_folder(w, d, NULL, NULL)) {
					imap_expunge_uids(w->im, set, NULL);
					store_remove_uids(db, dest, &j->replaces, 1);
				}
				g_free(set);
			}
			push_sync(w, dest, FALSE);
		} else {
			if (is_net(e) && j->tries < 2) {
				drop(w);
				retry = TRUE;
			}
			x->code = 1;
			x->text = g_strdup(e->message);
			g_error_free(e);
		}
	}
	folder_free(d);
	if (retry) {
		event_free(x);
		return FALSE;
	}
	if (j->done)
		post_to(x, j->done, j->user);
	else
		event_free(x);
	return TRUE;
}

static void do_search(Worker *w, sqlite3 *db, Job *j)
{
	Folder *f = store_folder(db, j->folder);
	Event *x = ev(w, EV_SEARCH);
	x->folder = j->folder;
	x->code = (int)j->serial;
	x->ids = g_array_new(FALSE, FALSE, sizeof(gint64));
	GError *e = NULL;
	if (f && select_folder(w, f, NULL, &e)) {
		GArray *uids = g_array_new(FALSE, FALSE, sizeof(guint32));
		char *crit;
		if (str_has_8bit(j->text, -1)) {
			crit = g_strdup_printf("TEXT %s", j->text);
		} else {
			char *q = imap_quote(j->text);
			crit = g_strdup_printf("TEXT %s", q);
			g_free(q);
		}
		if (imap_uid_search(w->im, crit, uids, &e)) {
			sqlite3_stmt *s = NULL;
			sqlite3_prepare_v2(db, "SELECT id FROM msgs WHERE folder=? AND uid=?", -1, &s, NULL);
			for (guint i = 0; i < uids->len && x->ids->len < 20000; i++) {
				sqlite3_reset(s);
				sqlite3_bind_int64(s, 1, j->folder);
				sqlite3_bind_int64(s, 2, g_array_index(uids, guint32, i));
				if (sqlite3_step(s) == SQLITE_ROW) {
					gint64 id = sqlite3_column_int64(s, 0);
					g_array_append_val(x->ids, id);
				}
			}
			sqlite3_finalize(s);
		}
		g_free(crit);
		g_array_unref(uids);
	}
	if (e) {
		if (is_net(e))
			drop(w);
		g_error_free(e);
	}
	post(x);
	folder_free(f);
}

static gpointer worker_main(gpointer p)
{
	Worker *w = p;
	sqlite3 *db = store_open();
	Job *first = g_new0(Job, 1);
	first->kind = J_FOLDERS;
	push(w, first, TRUE);
	while (!stopping(w)) {
		Job *j = g_async_queue_timeout_pop(w->q, (w->backoff ? w->backoff : 120) * G_USEC_PER_SEC);
		if (stopping(w)) {
			job_free(j);
			break;
		}
		if (!j) {
			/* nothing to do for a while: look at the open folder (and the Inbox, without IDLE) */
			if (w->blocked)
				continue;
			g_mutex_lock(&w->lock);
			gint64 open = w->open_folder;
			g_mutex_unlock(&w->lock);
			if (!w->idle_works)
				push_sync(w, store_folder_role(db, w->a->id, ROLE_INBOX), FALSE);
			if (open)
				push_sync(w, open, FALSE);
			if (!w->im) {
				Job *f = g_new0(Job, 1);
				f->kind = J_FOLDERS;
				push(w, f, TRUE);
			}
			continue;
		}
		if (j->kind == J_STOP) {
			job_free(j);
			break;
		}
		if (!ensure(w)) {
			if (j->kind == J_BODY) {
				Event *x = ev(w, EV_BODY);
				x->msg = j->msg;
				x->text = g_strdup(w->blocked ? "Mail can’t connect to this account until its problem is fixed."
							      : "Mail can’t reach the server just now.");
				post(x);
				job_free(j);
			} else if (j->kind == J_APPEND || j->kind == J_FLAGS || j->kind == J_MOVE || j->kind == J_DELETE) {
				/* changes wait for the connection */
				if (w->blocked) {
					if (j->kind == J_APPEND && j->done) {
						Event *x = ev(w, EV_DONE);
						x->code = 1;
						x->text = g_strdup("Mail can’t connect to this account.");
						post_to(x, j->done, j->user);
					}
					job_free(j);
				} else {
					push(w, j, TRUE);
				}
			} else {
				if (j->kind == J_SYNC) {
					g_mutex_lock(&w->lock);
					g_hash_table_remove(w->queued, &j->folder);
					g_mutex_unlock(&w->lock);
				}
				job_free(j);
			}
			/* wait before trying again (a new job may come in sooner) */
			for (int i = 0; i < (w->backoff ? w->backoff : 5) * 10 && !stopping(w) && !w->blocked; i++)
				g_usleep(100000);
			continue;
		}
		gboolean finished = TRUE;
		switch (j->kind) {
		case J_FOLDERS: do_folders(w, db); break;
		case J_SYNC: do_sync(w, db, j->folder, j->full); break;
		case J_MORE: do_more(w, db, j->folder); break;
		case J_BODY: do_body(w, db, j->msg); break;
		case J_FLAGS: case J_MOVE: case J_DELETE: finished = do_change(w, db, j); break;
		case J_APPEND: finished = do_append(w, db, j); break;
		case J_SEARCH: do_search(w, db, j); break;
		case J_STOP: break;
		}
		if (!finished && ++j->tries < 3) {
			push(w, j, TRUE);
			continue;
		}
		job_free(j);
		if (w->im)
			status(w, 0, NULL);
	}
	drop(w);
	store_close(db);
	return NULL;
}

/* ---- The idler ---- */

static gpointer idler_main(gpointer p)
{
	Worker *w = p;
	int backoff = 0;
	while (!stopping(w)) {
		if (w->blocked || backoff) {
			for (int i = 0; i < MAX(backoff, 2) * 10 && !stopping(w); i++)
				g_usleep(100000);
			if (w->blocked)
				continue;
		}
		GError *e = NULL;
		Imap *im = open_imap(w, &e);
		if (!im) {
			g_error_free(e);
			backoff = backoff ? MIN(backoff * 2, 300) : 10;
			continue;
		}
		g_mutex_lock(&w->lock);
		w->idle_im = im;
		g_mutex_unlock(&w->lock);
		backoff = 0;
		if (!imap_has(im, "IDLE")) {
			/* no IDLE: the worker looks every few minutes instead */
			w->idle_works = FALSE;
			g_mutex_lock(&w->lock);
			w->idle_im = NULL;
			g_mutex_unlock(&w->lock);
			imap_close(im);
			int every = setting_int("check-minutes", 5);
			for (int i = 0; i < MAX(every, 1) * 600 && !stopping(w); i++)
				g_usleep(100000);
			continue;
		}
		w->idle_works = TRUE;
		ImapSelected sel;
		gboolean ok = imap_select(im, "INBOX", TRUE, &sel, &e);
		while (ok && !stopping(w)) {
			gboolean ch = FALSE;
			/* RFC 2177: renew well within 29 minutes, which NAT boxes also like */
			ok = imap_idle(im, 24 * 60, &ch, &e);
			if (ok && ch) {
				sqlite3 *db = store_open();
				push_sync(w, store_folder_role(db, w->a->id, ROLE_INBOX), FALSE);
				store_close(db);
			}
		}
		g_clear_error(&e);
		g_mutex_lock(&w->lock);
		w->idle_im = NULL;
		g_mutex_unlock(&w->lock);
		imap_close(im);
		if (!stopping(w))
			backoff = 5;
	}
	return NULL;
}

/* ---- The window's side ---- */

void sync_start(Account *a)
{
	if (a->worker || !a->enabled)
		return;
	Worker *w = g_new0(Worker, 1);
	w->a = account_copy(a);
	w->q = g_async_queue_new_full((GDestroyNotify)job_free);
	g_mutex_init(&w->lock);
	w->queued = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
	w->more = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, (GDestroyNotify)g_array_unref);
	a->worker = w;
	w->thread = g_thread_new("mail-worker", worker_main, w);
	w->idler = g_thread_new("mail-idle", idler_main, w);
}

static gpointer reap(gpointer p)
{
	Worker *w = p;
	g_thread_join(w->thread);
	g_thread_join(w->idler);
	g_async_queue_unref(w->q);
	g_hash_table_unref(w->queued);
	g_hash_table_unref(w->more);
	g_mutex_clear(&w->lock);
	account_free(w->a);
	g_free(w);
	return NULL;
}

void sync_stop(Account *a)
{
	Worker *w = a->worker;
	if (!w)
		return;
	a->worker = NULL;
	g_atomic_int_set(&w->stop, 1);
	g_mutex_lock(&w->lock);
	imap_wake(w->im);
	imap_wake(w->idle_im);
	g_mutex_unlock(&w->lock);
	Job *j = g_new0(Job, 1);
	j->kind = J_STOP;
	g_async_queue_push_front(w->q, j);
	/* the threads finish on their own; someone waits for them, not the window */
	g_thread_unref(g_thread_new("mail-reap", reap, w));
}

void sync_restart(Account *a)
{
	sync_stop(a);
	sync_start(a);
}

static Worker *W(Account *a)
{
	return a ? a->worker : NULL;
}

void sync_get_mail(Account *a)
{
	Worker *w = W(a);
	if (!w)
		return;
	w->blocked = FALSE;
	Job *j = g_new0(Job, 1);
	j->kind = J_FOLDERS;
	push(w, j, FALSE);
	g_mutex_lock(&w->lock);
	gint64 open = w->open_folder;
	g_mutex_unlock(&w->lock);
	push_sync(w, open, FALSE);
}

void sync_open_folder(Account *a, gint64 folder)
{
	Worker *w = W(a);
	if (!w)
		return;
	g_mutex_lock(&w->lock);
	w->open_folder = folder;
	g_mutex_unlock(&w->lock);
	push_sync(w, folder, FALSE);
}

void sync_fetch_body(Account *a, gint64 msg)
{
	Worker *w = W(a);
	if (!w) {
		Event *e = g_new0(Event, 1);
		e->kind = EV_BODY;
		e->acct = g_strdup(a ? a->id : "");
		e->msg = msg;
		e->text = g_strdup("This account is turned off.");
		post(e);
		return;
	}
	Job *j = g_new0(Job, 1);
	j->kind = J_BODY;
	j->msg = msg;
	push(w, j, TRUE);
}

static void change_job(Account *a, JobKind k, gint64 folder, GArray *uids, gboolean add, int flags, gint64 dest)
{
	Worker *w = W(a);
	if (!w || !uids || !uids->len)
		return;
	Job *j = g_new0(Job, 1);
	j->kind = k;
	j->folder = folder;
	j->uids = g_array_ref(uids);
	j->add = add;
	j->flags = flags;
	j->dest = dest;
	push(w, j, TRUE);
}

void sync_set_flags(Account *a, gint64 folder, GArray *uids, gboolean add, int flags)
{
	change_job(a, J_FLAGS, folder, uids, add, flags, 0);
}

void sync_move(Account *a, gint64 folder, GArray *uids, gint64 dest)
{
	change_job(a, J_MOVE, folder, uids, FALSE, 0, dest);
}

void sync_delete(Account *a, gint64 folder, GArray *uids)
{
	change_job(a, J_DELETE, folder, uids, FALSE, 0, 0);
}

void sync_expunge(Account *a, gint64 folder, GArray *uids)
{
	/* change_job, marked to skip the Trash */
	Worker *w = W(a);
	if (!w || !uids || !uids->len)
		return;
	Job *j = g_new0(Job, 1);
	j->kind = J_DELETE;
	j->forever = TRUE;
	j->folder = folder;
	j->uids = g_array_ref(uids);
	push(w, j, TRUE);
}

void sync_append(Account *a, int role, GBytes *msg, int flags, guint32 replaces, JobDone done, gpointer user)
{
	Worker *w = W(a);
	if (!w) {
		if (done) {
			Event *e = g_new0(Event, 1);
			e->kind = EV_DONE;
			e->code = 1;
			e->text = g_strdup("This account is turned off.");
			post_to(e, done, user);
		}
		return;
	}
	Job *j = g_new0(Job, 1);
	j->kind = J_APPEND;
	j->role = role;
	j->bytes = g_bytes_ref(msg);
	j->flags = flags;
	j->replaces = replaces;
	j->done = done;
	j->user = user;
	push(w, j, FALSE);
}

void sync_search(Account *a, gint64 folder, const char *text, guint serial)
{
	Worker *w = W(a);
	if (!w)
		return;
	Job *j = g_new0(Job, 1);
	j->kind = J_SEARCH;
	j->folder = folder;
	j->text = g_strdup(text);
	j->serial = serial;
	push(w, j, TRUE);
}

typedef struct {
	Account *a;           /* a copy */
	GPtrArray *rcpts;
	GBytes *msg;
	JobDone done;
	gpointer user;
} Send;

static gpointer send_main(gpointer p)
{
	Send *s = p;
	char *pass = secret_lookup(s->a->id);
	GError *e = NULL;
	Event *x = g_new0(Event, 1);
	x->kind = EV_DONE;
	x->acct = g_strdup(s->a->id);
	gboolean ok = smtp_send(s->a->smtp_host, s->a->smtp_port, s->a->smtp_sec == SEC_TLS,
				s->a->smtp_user && *s->a->smtp_user ? s->a->smtp_user : s->a->email, pass, s->a->email,
				s->rcpts, s->msg, &e);
	wipe_free(pass);
	if (!ok) {
		x->code = e->code == MAIL_ERR_CERT ? 2 : 1;
		x->text = g_strdup(e->message);
		if (e->code == MAIL_ERR_CERT)
			x->cert = conn_take_cert_problem();
		g_error_free(e);
	}
	post_to(x, s->done, s->user);
	g_ptr_array_free(s->rcpts, TRUE);
	g_bytes_unref(s->msg);
	account_free(s->a);
	g_free(s);
	return NULL;
}

void sync_send(Account *a, GPtrArray *rcpts, GBytes *msg, JobDone done, gpointer user)
{
	Send *s = g_new0(Send, 1);
	s->a = account_copy(a);
	s->rcpts = g_ptr_array_new_with_free_func(g_free);
	for (guint i = 0; i < rcpts->len; i++)
		g_ptr_array_add(s->rcpts, g_strdup(rcpts->pdata[i]));
	s->msg = g_bytes_ref(msg);
	s->done = done;
	s->user = user;
	g_thread_unref(g_thread_new("mail-send", send_main, s));
}
