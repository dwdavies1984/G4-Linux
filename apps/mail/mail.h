/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Mail: G4 Linux's email program, in the spirit of the Mac's Mail (in the modern
 * layout: mailboxes, the message list and the message, side by side).
 * Shared declarations for its parts:
 *
 *   main.c      starting, the look (CSS, light and dark), keys, the command line
 *   util.c      small helpers: folders on disk, dates, random numbers, encoders
 *   mime.c      reading messages: MIME parts, transfer encodings, character sets,
 *               RFC 2047 headers, RFC 2231 parameters, addresses, HTML as text
 *   build.c     writing messages: headers, quoted-printable, attachments
 *   tls.c       connections: TCP with a time limit, TLS with OpenSSL, certificates
 *   imap.c      the IMAP protocol: responses, LIST, SELECT, FETCH, IDLE...
 *   smtp.c      the SMTP protocol: sending
 *   store.c     the local cache (SQLite): folders, headers, recently read messages
 *   sync.c      each account's worker threads: keeping the cache up to date, IDLE
 *   account.c   accounts: settings, known providers, autoconfig, passwords, logging in
 *   oauth.c     signing in with Google and Microsoft (OAuth 2.0 in the browser, PKCE)
 *   icons.c     the toolbar's and sidebar's pictures, drawn with cairo
 *   window.c    the main window: toolbar, favourites bar, sidebar, message list
 *   viewer.c    the message itself: header, body (WebKit or text), attachments
 *   compose.c   writing: new messages, replies, forwards, drafts
 *   prefs.c     Preferences, adding an account, the bad-certificate sheet
 *   notify.c    new-mail notifications and the Dock's badge
 *   contacts.c  addresses from Contacts' cards (~/.local/share/g4linux/contacts)
 *
 * Nothing here ever logs a password or a message's text: G4_MAIL_DEBUG=1 logs which
 * commands go to the server and the first words of its answers, and no more.
 */
#pragma once
#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <sqlite3.h>
#include <string.h>
#include <stdint.h>

#define APP_NAME "Mail"
#define APP_ID "org.g4linux.Mail"
#define MAIL_VERSION "1.0"

/* ---- util.c ---- */
extern gboolean mail_debug;                 /* G4_MAIL_DEBUG=1 */
void dbg(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
const char *dir_config(void);              /* ~/.config/g4linux/mail (made, 0700) */
const char *dir_data(void);                /* ~/.local/share/g4linux/mail (made, 0700) */
const char *dir_runtime(void);             /* $XDG_RUNTIME_DIR/g4-mail (made, 0700) */
char *fmt_list_date(gint64 t);             /* "4:05 pm", "Yesterday", "Tuesday", "29/09/19" */
char *fmt_long_date(gint64 t);             /* "29 September 2019 at 6:24 pm" */
char *fmt_size(gint64 bytes);              /* "12 KB" */
char *rfc5322_date(gint64 t);              /* "Tue, 15 Dec 2026 13:45:00 +1300" (English, always) */
gint64 parse_rfc5322_date(const char *s);  /* 0 if it can't be read */
void random_hex(char *out, int nbytes);    /* 2*nbytes hex digits and a NUL */
char *str_squash(const char *s);           /* runs of white space as one space, trimmed */
char *str_ellipsize(const char *s, int max_chars);
gboolean str_has_8bit(const char *s, gssize n);
int str_ncase_has_prefix(const char *s, const char *prefix);
guint64 hash64(const char *s);             /* FNV-1a, the same on any byte order */
void wipe_free(char *s);                   /* for passwords: zeroed, then freed */
char *mutf7_decode(const char *s);         /* IMAP's modified UTF-7 mailbox names */
char *mutf7_encode(const char *s);
char *imap_quote(const char *s);           /* "..." with \ and " escaped */

/* ---- mime.c ---- */
typedef struct Part Part;
struct Part {
	char *type, *subtype;          /* lower case: "text", "plain" */
	GHashTable *params;            /* lower-case name -> UTF-8 value (RFC 2231 joined) */
	char *disposition;             /* "inline", "attachment" or NULL */
	char *filename;                /* UTF-8, from the disposition or the type's name */
	char *cid;                     /* Content-ID, without <> */
	char *encoding;                /* the transfer encoding, lower case */
	const char *head;              /* the part's header block, in the message's bytes */
	gsize head_len;
	const char *body;              /* its body, still encoded */
	gsize body_len;
	GPtrArray *kids;               /* Part*: a multipart's parts, or a message/rfc822's message */
	Part *parent;
	int depth;
};

typedef struct {
	GBytes *raw;
	Part *root;
	char *subject, *from, *to, *cc, *reply_to, *date_s, *msgid, *in_reply_to, *refs;  /* decoded */
	gint64 date;
} Message;

Message *mime_parse(GBytes *raw);
void mime_free(Message *m);
char *mime_header(const char *head, gsize len, const char *name);   /* raw, unfolded, or NULL */
char *mime_header_decoded(const char *head, gsize len, const char *name);
GBytes *mime_decode_body(const Part *p);       /* transfer encoding undone */
char *mime_part_text(const Part *p);           /* decoded, as UTF-8 text */
const char *mime_param(const Part *p, const char *name);
gboolean mime_is_attachment(const Part *p);
void mime_attachments(Message *m, GPtrArray *out);          /* Part*, not owned */
const Part *mime_best_text(Message *m, gboolean prefer_html, gboolean *is_html);
const Part *mime_find_cid(Message *m, const char *cid);
char *rfc2047_decode(const char *s);           /* header text to UTF-8 */
char *charset_to_utf8(const char *bytes, gssize len, const char *charset);
GBytes *qp_decode(const char *s, gsize len, gboolean header);
GBytes *b64_decode(const char *s, gsize len);
GBytes *uu_decode(const char *s, gsize len);
char *html_to_text(const char *html, gsize len);   /* readable text, links kept */
char *flowed_to_text(const char *text, gboolean delsp);
char *make_preview(const char *text, int max_chars);
gboolean html_has_remote(const char *html);

typedef struct { char *name, *addr; } Addr;  /* name may be NULL */
GPtrArray *addr_parse(const char *s);          /* Addr*, free with addr_list_free */
void addr_list_free(GPtrArray *a);
void addr_free(Addr *a);
char *addr_format(const Addr *a);              /* "Name <a@b>" for display */
char *addr_list_format(GPtrArray *list);
gboolean addr_valid(const char *addr);

/* ---- build.c ---- */
typedef struct {
	char *path;            /* a file to attach, or NULL if data is set */
	GBytes *data;
	char *name, *type;     /* file name; MIME type (guessed if NULL) */
} Attach;
void attach_free(Attach *a);

typedef struct {
	char *from_name, *from_addr;
	char *to, *cc, *bcc;           /* as typed: address lists */
	char *subject, *body;          /* UTF-8; the body in plain text */
	char *in_reply_to, *references;
	GPtrArray *attachments;        /* Attach* */
	gboolean include_bcc;          /* drafts and the Sent copy keep Bcc; the copy sent doesn't */
	char *msgid;                   /* set if NULL */
} Outgoing;

GBytes *build_message(Outgoing *o, GError **err);
char *encode_header_words(const char *s, int used);   /* RFC 2047, folded */
char *encode_address_list(GPtrArray *addrs, int used);
char *qp_encode(const char *s, gsize len);
char *b64_encode_lines(const guchar *s, gsize len);
char *new_message_id(const char *from_addr);

/* ---- tls.c ---- */
#define MAIL_ERROR mail_error_quark()
GQuark mail_error_quark(void);
enum {
	MAIL_ERR_NET,          /* can't reach the server, or the connection broke */
	MAIL_ERR_CERT,         /* the server's certificate isn't trusted */
	MAIL_ERR_TLS,          /* no TLS (STARTTLS refused), or the handshake failed */
	MAIL_ERR_AUTH,         /* the name or password was refused */
	MAIL_ERR_PROTO,        /* the server said NO or BAD, or made no sense */
	MAIL_ERR_CANCELLED,
	MAIL_ERR_TIMEOUT,
	MAIL_ERR_NO_PASSWORD,
	MAIL_ERR_SIGNIN,       /* signed in with Google or Microsoft, and that sign-in has ended: sign in again */
};

typedef struct {
	char *host;
	int port;
	char *subject, *issuer, *names;      /* names: the DNS names it's for */
	char *not_before, *not_after;
	char *sha256;                        /* AA:BB:... */
	char *problem;                       /* why it isn't trusted, in words */
	int verify_error;
} CertInfo;
void cert_info_free(CertInfo *c);
CertInfo *cert_info_copy(const CertInfo *c);

typedef struct Conn Conn;
Conn *conn_open(const char *host, int port, gboolean tls, int timeout_s, GError **err);
gboolean conn_starttls(Conn *c, GError **err);
void conn_close(Conn *c);
gboolean conn_write(Conn *c, const void *buf, gsize n, GError **err);
gboolean conn_printf(Conn *c, GError **err, const char *fmt, ...) G_GNUC_PRINTF(3, 4);
/* A line, without its CRLF. timeout_ms < 0: the connection's own. FALSE on error. */
gboolean conn_read_line(Conn *c, GString *out, int timeout_ms, GError **err);
gboolean conn_read_bytes(Conn *c, GString *out, gsize n, GError **err);
void conn_wake(Conn *c);                 /* from another thread: a waiting read returns */
gboolean conn_woken(Conn *c);
const char *conn_tls_summary(Conn *c);   /* "TLS 1.3, X25519MLKEM768 (post-quantum)" */
CertInfo *conn_take_cert_problem(void);  /* this thread's last refused certificate */
void tls_trust(const char *host, int port, const char *sha256);
gboolean tls_is_trusted(const char *host, int port, const char *sha256);

/* ---- imap.c ---- */
typedef enum { N_ATOM, N_STRING, N_LIST, N_NIL } NodeType;
typedef struct Node {
	NodeType t;
	char *s;               /* atom or string bytes (NUL-terminated); NULL for lists and NIL */
	gsize len;
	GPtrArray *kids;       /* Node*, for lists */
} Node;

enum { F_SEEN = 1, F_ANSWERED = 2, F_FLAGGED = 4, F_DELETED = 8, F_DRAFT = 16, F_FORWARDED = 32, F_JUNK = 64 };
enum { ROLE_NONE, ROLE_INBOX, ROLE_DRAFTS, ROLE_SENT, ROLE_JUNK, ROLE_TRASH, ROLE_ARCHIVE, ROLE_ALL, ROLE_FLAGGED };
enum { FOLDER_NOSELECT = 1, FOLDER_HASCHILDREN = 2 };

typedef struct {
	char *path, *name;     /* path as the server has it (modified UTF-7); name for people */
	char delim;
	int role, flags;
	int unseen, total;     /* -1: unknown */
} ImapFolder;

typedef struct {
	guint32 uid;
	int flags;
	gint64 date;
	gint64 size;
	char *from_name, *from_addr, *to_list, *cc_list, *reply_to, *subject;
	char *msgid, *in_reply_to, *refs;
	char *preview;
	gboolean attach;
	/* for working out a preview: the first text part's section, encoding, charset */
	char *text_section, *text_encoding, *text_charset;
	gboolean text_html;
} ImapHeader;
void imap_header_free(ImapHeader *h);

typedef struct Imap Imap;
typedef void (*ImapUntagged)(Imap *im, const char *kind, guint32 num, Node *data, gpointer user);
/* secret: the password, or with bearer an OAuth access token (SASL XOAUTH2, or
 * OAUTHBEARER where only that is offered) */
Imap *imap_connect(const char *host, int port, gboolean tls, const char *user, const char *secret, gboolean bearer,
		   GError **err);
void imap_close(Imap *im);
gboolean imap_has(Imap *im, const char *cap);
const char *imap_tls_summary(Imap *im);
gboolean imap_list(Imap *im, GPtrArray *out, GError **err);                  /* ImapFolder* */
gboolean imap_status(Imap *im, ImapFolder *f, GError **err);
typedef struct { guint32 uidvalidity, uidnext, exists; guint64 modseq; gboolean readonly; } ImapSelected;
gboolean imap_select(Imap *im, const char *path, gboolean readonly, ImapSelected *out, GError **err);
const char *imap_selected(Imap *im);
gboolean imap_uid_search(Imap *im, const char *criteria, GArray *uids, GError **err);   /* guint32 */
gboolean imap_fetch_headers(Imap *im, const char *uidset, gboolean want_preview, GPtrArray *out, GError **err);
gboolean imap_fetch_partial(Imap *im, const char *uidset, const char *section, int bytes, GHashTable *out, GError **err); /* uid -> GBytes */
gboolean imap_fetch_flags(Imap *im, const char *uidset, guint64 changedsince, GArray *uids, GArray *flags, guint64 *modseq, GError **err);
GBytes *imap_fetch_message(Imap *im, guint32 uid, GError **err);
gboolean imap_store(Imap *im, const char *uidset, gboolean add, int flags, GError **err);
gboolean imap_move(Imap *im, const char *uidset, const char *dest, GError **err);
gboolean imap_expunge_uids(Imap *im, const char *uidset, GError **err);
gboolean imap_append(Imap *im, const char *path, int flags, GBytes *msg, guint32 *new_uid, GError **err);
gboolean imap_noop(Imap *im, GError **err);
/* IDLE on the selected folder until something changes there (TRUE), the time is up
 * (TRUE, *changed FALSE) or conn_wake() (FALSE with MAIL_ERR_CANCELLED). */
gboolean imap_idle(Imap *im, int max_s, gboolean *changed, GError **err);
void imap_wake(Imap *im);
gboolean imap_had_expunge(Imap *im);     /* since the last select (and cleared) */
char *uidset_from_array(const guint32 *uids, guint n);   /* "1:5,9,12:14" */
int flags_from_node(Node *list);
char *flags_to_imap(int flags);
/* response parsing, for the tests */
Node *imap_parse_string(const char *s, gsize len);
gboolean imap_refusal_is_auth(const char *text);   /* "[ALERT] Application-specific password required..." */
void node_free(Node *n);

/* ---- smtp.c ---- */
gboolean smtp_send(const char *host, int port, gboolean tls, const char *user, const char *secret, gboolean bearer,
		   const char *from, GPtrArray *rcpts, GBytes *msg, GError **err);
gboolean smtp_check(const char *host, int port, gboolean tls, const char *user, const char *secret, gboolean bearer,
		    GError **err);

/* ---- account.c ---- */
typedef enum { SEC_TLS, SEC_STARTTLS } Security;   /* never in the clear */

typedef struct Account {
	char *id;                      /* "a1": its group in accounts.conf */
	char *desc, *name, *email;
	char *imap_host, *imap_user;
	int imap_port;
	Security imap_sec;
	char *smtp_host, *smtp_user;
	int smtp_port;
	Security smtp_sec;
	char *signature;
	char *provider;                /* "gmail", "icloud"... or "other" */
	gboolean oauth;                /* signed in with Google or Microsoft: the keychain keeps a refresh token */
	gboolean server_saves_sent;    /* Gmail and Outlook keep their own copy */
	gboolean enabled;
	/* while running */
	struct Worker *worker;
	char *status;                  /* the last problem, for people, or NULL */
	char *tls_summary;
} Account;

extern GPtrArray *accounts;        /* Account* */
void accounts_load(void);
void accounts_save(void);
Account *account_new(void);
Account *account_by_id(const char *id);
Account *account_copy(const Account *a);   /* settings only */
void account_free(Account *a);
void account_remove(Account *a);

/* A provider that takes only app passwords from mail programs: how to make one, for
 * the sheet that asks for it (prefs.c), up front when adding the account and again
 * whenever the provider refuses it. */
typedef struct {
	const char *headline;          /* "Google needs an app password for Mail." */
	const char *who;               /* "Google": "Your normal Google password won’t work here." */
	const char *steps[3];
	const char *button, *url;      /* "Open Google’s App Passwords Page", the page */
	int length;                    /* its length without spaces (Google's: 16), or 0 */
} AppPassword;

typedef struct {
	const char *id, *label, *domains, *imap_host, *smtp_host;
	int imap_port, smtp_port;
	Security imap_sec, smtp_sec;
	gboolean saves_sent;
	const char *note;              /* how to get a password it will take */
	gboolean needs_oauth;
	const AppPassword *app_password;   /* only app passwords work there, or NULL */
} Provider;
extern const Provider providers[];
const Provider *provider_by_id(const char *id);
const Provider *provider_for_email(const char *email);
/* The account's provider: by its setting, else by its IMAP server (an "other" account
 * typed in by hand at imap.gmail.com is still Google's). NULL: none Mail knows. */
const Provider *provider_for_account(const Account *a);
const AppPassword *app_password_for(const Account *a);
void account_use_provider(Account *a, const Provider *p);   /* its servers, ports, user names */
/* An app password as pasted: the spaces it's shown with (and any other white space,
 * non-breaking too) taken out. */
char *app_password_clean(const char *typed);
/* Looks the settings up (built in, the domain's autoconfig, Mozilla's ISPDB, MX,
 * then guesses). Blocking: call from a thread. Fills host, port, security, user. */
gboolean autoconfig_find(Account *a, GString *log, GError **err);

/* Logging in as the account, with its password or (signed in with Google or Microsoft)
 * an access token, refreshed and tried once more if the server refuses one Mail had
 * kept. Blocking: from a thread. */
Imap *account_imap_connect(Account *a, GError **err);
gboolean account_smtp(Account *a, GPtrArray *rcpts, GBytes *msg, GError **err);   /* msg NULL: only log in */

/* Passwords (and sign-in tokens): the login keychain, else the Secret Service, else a
 * file only you can read. */
gboolean secret_store(const char *acct_id, const char *password, GError **err);
gboolean secret_store_labelled(const char *acct_id, const char *secret, const char *label, GError **err);
char *secret_lookup(const char *acct_id);     /* wipe_free() it */
void secret_forget(const char *acct_id);
const char *secret_where(void);               /* for people: where they're kept */
const char *secret_where_kind(gboolean signin);   /* the same, for a sign-in with Google or Microsoft */

/* ---- oauth.c ---- */
/* "google" or "microsoft": the provider's sign-in, if Mail has one for it */
const char *oauth_service_for_provider(const Provider *p);
const char *oauth_service_for(const Account *a);
const char *oauth_name(const char *service);              /* "Google", "Microsoft" */
/* G4 Linux's registration with that provider is in oauth.conf (shipped empty until it is) */
gboolean oauth_configured(const char *service);

/* The sign-in, in the default browser (never inside Mail: Google refuses embedded
 * views): Mail listens on 127.0.0.1 at a random port and opens the provider's page;
 * the provider sends the browser back there with a code, which Mail exchanges (with
 * its PKCE verifier) for tokens. done() runs on the calling thread's main context,
 * once, unless the flow is cancelled first. */
typedef struct OAuthFlow OAuthFlow;
typedef void (*OAuthDone)(const char *refresh_token, const char *access_token, int expires_in, const GError *err,
			  gpointer user);
OAuthFlow *oauth_signin(const char *service, const char *login_hint, OAuthDone done, gpointer user, GError **err);
const char *oauth_flow_url(OAuthFlow *f);
gboolean oauth_flow_reopen(OAuthFlow *f, GError **err);   /* the page again, in the browser */
void oauth_flow_cancel(OAuthFlow *f);                      /* no done(); the port closes */

/* An access token for the account (from memory while it lasts, else from its refresh
 * token). force: a new one (the server refused the last). *fresh: it was just made.
 * MAIL_ERR_SIGNIN: the provider ended the sign-in (revoked, expired): sign in again.
 * Blocking: from a thread. */
char *oauth_access_token(Account *a, gboolean force, gboolean *fresh, GError **err);
void oauth_remember(const char *acct_id, const char *access_token, int expires_in);
void oauth_forget(const char *acct_id);
/* for the tests */
char *oauth_json_get(const char *json, const char *key);   /* a top-level string or number */
char *oauth_pkce_challenge(const char *verifier);          /* BASE64URL(SHA-256) */

/* ---- store.c ---- */
typedef struct {
	gint64 id;
	char *account, *path, *name;
	char delim;
	int role, flags;
	gint64 uidvalidity, uidnext, modseq;
	int unseen, total;
} Folder;
void folder_free(Folder *f);

typedef struct {
	gint64 id, folder;
	guint32 uid;
	int flags;
	gint64 date, size, thread;
	char *from_name, *from_addr, *to_list, *cc_list, *reply_to, *subject;
	char *msgid, *in_reply_to, *refs, *preview;
	gboolean attach;
} Msg;
void msg_free(Msg *m);

sqlite3 *store_open(void);                    /* one per thread */
void store_close(sqlite3 *db);
Folder *store_folder(sqlite3 *db, gint64 id);
Folder *store_folder_by_path(sqlite3 *db, const char *acct, const char *path);
GPtrArray *store_folders(sqlite3 *db, const char *acct);      /* Folder*, sorted for the sidebar */
gint64 store_folder_role(sqlite3 *db, const char *acct, int role);
void store_sync_folders(sqlite3 *db, const char *acct, GPtrArray *imap_folders);
void store_folder_set_state(sqlite3 *db, gint64 id, gint64 uidvalidity, gint64 uidnext, gint64 modseq);
void store_folder_set_counts(sqlite3 *db, gint64 id, int unseen, int total);
void store_folder_clear(sqlite3 *db, gint64 id);
void store_folder_recount(sqlite3 *db, gint64 id);
void store_forget_account(sqlite3 *db, const char *acct);
GArray *store_uids(sqlite3 *db, gint64 folder);               /* guint32, ascending */
guint32 store_max_uid(sqlite3 *db, gint64 folder);
void store_add_headers(sqlite3 *db, gint64 folder, GPtrArray *headers);   /* ImapHeader* */
void store_set_preview(sqlite3 *db, gint64 folder, guint32 uid, const char *preview);
void store_remove_uids(sqlite3 *db, gint64 folder, const guint32 *uids, guint n);
void store_set_flags_uid(sqlite3 *db, gint64 folder, guint32 uid, int flags);
void store_set_flags(sqlite3 *db, gint64 msg, int flags);
void store_remove_msg(sqlite3 *db, gint64 msg);
Msg *store_msg(sqlite3 *db, gint64 id);
GBytes *store_body(sqlite3 *db, gint64 msg);
void store_put_body(sqlite3 *db, gint64 msg, GBytes *raw);
GArray *store_thread(sqlite3 *db, gint64 thread, const gint64 *folders, int nfolders);  /* gint64 ids, newest first */
int store_unseen(sqlite3 *db, const gint64 *folders, int n);
gboolean store_begin(sqlite3 *db);
void store_commit(sqlite3 *db);
GPtrArray *store_recent_addresses(sqlite3 *db, int max);      /* char* "Name <addr>" */

/* ---- sync.c ---- */
typedef enum {
	EV_STATUS, EV_FOLDERS, EV_FOLDER_CHANGED, EV_BODY, EV_ERROR, EV_CERT, EV_NEW_MAIL,
	EV_SEARCH, EV_DONE, EV_ONLINE,
} EventKind;

typedef struct {
	EventKind kind;
	char *acct;
	gint64 folder, msg;
	GBytes *bytes;
	GArray *ids;           /* gint64 */
	char *text;
	int code;              /* MAIL_ERR_..., or a job's result */
	CertInfo *cert;
	gpointer tag;          /* the job's caller's */
	guint32 uid;
} Event;
void event_free(Event *e);

typedef void (*JobDone)(Event *e, gpointer user);

void sync_start(Account *a);
void sync_stop(Account *a);
void sync_restart(Account *a);
void sync_get_mail(Account *a);                       /* folders, the inbox, the open folder */
void sync_open_folder(Account *a, gint64 folder);      /* the folder being looked at */
void sync_fetch_body(Account *a, gint64 msg);
void sync_set_flags(Account *a, gint64 folder, GArray *uids, gboolean add, int flags);
void sync_move(Account *a, gint64 folder, GArray *uids, gint64 dest);
void sync_delete(Account *a, gint64 folder, GArray *uids);   /* to the Trash, or for good from it */
void sync_expunge(Account *a, gint64 folder, GArray *uids);  /* for good, wherever it is (an old draft) */
void sync_append(Account *a, int role, GBytes *msg, int flags, guint32 replaces_uid, JobDone done, gpointer user);
void sync_search(Account *a, gint64 folder, const char *text, guint serial);
void sync_send(Account *a, GPtrArray *rcpts, GBytes *msg, JobDone done, gpointer user);
/* the main thread's handler for events from the workers (window.c) */
void ui_event(Event *e);
/* a new message's window: its toolbar shares the lights' row (no title row), glass menus (window.c) */
void window_dress_compose(GtkWindow *w, GtkWidget *toolbar);

/* ---- icons.c ---- */
typedef enum {
	IC_GET_MAIL, IC_COMPOSE, IC_ARCHIVE, IC_TRASH, IC_JUNK, IC_REPLY, IC_REPLY_ALL, IC_FORWARD,
	IC_FLAG, IC_MOVE, IC_SIDEBAR, IC_FILTER, IC_SEND, IC_ATTACH, IC_INBOX, IC_DRAFTS, IC_SENT,
	IC_FOLDER, IC_CHEVRON, IC_GEAR, IC_WARNING, IC_REPLIED, IC_FORWARDED, IC_SEARCH, IC_HEADER,
	IC_LOCK, IC_ALL, IC_ACCOUNTS, IC_GENERAL, IC_VIEWING, IC_COMPOSING, IC_SIGNATURE, IC_EMOJI, IC_PHOTO, IC_COUNT
} IconId;
void icon_draw(cairo_t *cr, IconId id, double x, double y, double size, const GdkRGBA *c);
GtkWidget *icon_widget(IconId id, int size);          /* draws in its style's colour */
GtkWidget *icon_button(IconId id, const char *tip);
GtkWidget *color_icon_widget(IconId id, int size);    /* the big coloured ones in Preferences */
IconId role_icon(int role);

/* ---- main.c ---- */
extern GtkApplication *app;
extern GKeyFile *settings;
extern gboolean dark;
void settings_save(void);
int setting_int(const char *key, int def);
gboolean setting_bool(const char *key, gboolean def);
char *setting_str(const char *key, const char *def);
void set_setting_int(const char *key, int v);
void set_setting_bool(const char *key, gboolean v);
void set_setting_str(const char *key, const char *v);
void apply_appearance(void);
void open_uri(GtkWindow *parent, const char *uri);
GtkWidget *message_dialog(GtkWindow *parent, GtkMessageType type, const char *primary, const char *secondary);

/* ---- window.c ---- */
extern GtkWindow *main_window;
extern sqlite3 *ui_db;
GtkWindow *window_new(void);
void window_menus_install(void);   /* the menu bar's menus (once, at start) */
void window_folders_changed(const char *acct);
void window_accounts_changed(void);
void window_show_status(Account *a);
void window_cert_closed(const char *acct);
void window_select_message(gint64 msg);
void window_refresh_list(void);
void window_update_counts(void);
Account *window_current_account(void);
gint64 window_current_folder(void);

/* ---- viewer.c ---- */
typedef struct Viewer Viewer;
Viewer *viewer_new(void);
GtkWidget *viewer_widget(Viewer *v);
void viewer_show(Viewer *v, gint64 msg, GArray *thread);   /* 0: nothing */
void viewer_body_arrived(Viewer *v, gint64 msg, GBytes *raw, const char *error);
gint64 viewer_msg(Viewer *v);
void viewer_print(Viewer *v, GtkWindow *parent);            /* File › Print */
Message *viewer_message(Viewer *v);                         /* the parsed message, if loaded */
void viewer_restyle(Viewer *v);
void open_attachment(GtkWindow *parent, const Part *p, gboolean save);

/* ---- compose.c ---- */
typedef enum { C_NEW, C_REPLY, C_REPLY_ALL, C_FORWARD, C_DRAFT } ComposeKind;
void compose_new(Account *a, const char *mailto, char **attach);   /* attach: file paths, or NULL */
void compose_from(ComposeKind kind, gint64 msg, Message *m);
gboolean compose_any_open(void);

/* ---- prefs.c ---- */
void prefs_show(int page);
void setup_account_sheet(GtkWindow *parent);
/* an app password's where that's all that works; signing in again where the account
 * signs in with Google or Microsoft */
void password_sheet(GtkWindow *parent, Account *a, const char *why);
void cert_sheet(GtkWindow *parent, Account *a, CertInfo *c);
void account_info_sheet(GtkWindow *parent, Account *a);

/* ---- contacts.c ---- */
GPtrArray *contacts_addresses(void);         /* char* "Name <a@b>", from every address book */

/* ---- notify.c ---- */
void notify_init(void);
void notify_new_mail(Account *a, GArray *ids);
void notify_badge(int unread);
