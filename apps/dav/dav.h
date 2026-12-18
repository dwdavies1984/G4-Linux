/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The parts Calendar (g4-calendar) and Contacts (g4-contacts) share: Internet accounts,
 * their passwords, and keeping folders of events or cards in step with a CalDAV or
 * CardDAV server. Each program's package carries a copy of this folder.
 *
 *   accounts.c     the accounts (~/.config/g4linux/accounts.ini, shared by both programs)
 *                  and their passwords (the keyring through libsecret, where there is one,
 *                  or else a file only you can read)
 *   http.c         talking to a server: WebDAV requests over libsoup, the XML they answer
 *                  with, finding a person's calendars or address books
 *   sync.c         the two-way sync of "vdir" folders (one folder per calendar or address
 *                  book, one file per event or card), in a thread of its own
 *   accounts-ui.c  the Accounts pane of each program's settings, and adding an account
 *
 * Storage is the vdir layout that vdirsyncer, khal and khard use, so other programs can
 * read it: a root folder (~/.local/share/g4linux/calendars, .../contacts), a folder per
 * collection with its name in "displayname" and colour in "color" (#RRGGBB), and one
 * .ics or .vcf file per item. A collection that belongs to an account also has
 * ".g4sync.ini": where it lives on the server and what each file was when last synced.
 * A folder without one is "On My Mac": local only.
 *
 * Nothing in the sync thread touches GTK or libical: it moves bytes between files and
 * the server. The programs read the files.
 */
#pragma once

#include <glib.h>
#include <gio/gio.h>

/* ---- Accounts: accounts.c ---- */

typedef enum {
	PROV_ICLOUD,
	PROV_FASTMAIL,
	PROV_GOOGLE,
	PROV_OTHER,
	PROV_COUNT
} Provider;

typedef struct {
	char *id;               /* the account's own short name, as in accounts.ini */
	char *name;             /* what the sidebar shows: "iCloud", "Work" */
	Provider provider;
	char *user;             /* the user name, usually the email address */
	char *caldav, *carddav; /* where to start looking for calendars and address books ("" for none) */
	gboolean calendars;     /* use it for Calendar */
	gboolean contacts;      /* and for Contacts */
	int refresh;            /* minutes between syncs in the background; 0: only when asked */
	gboolean insecure_ok;   /* the person agreed to send the password without encryption */
} Account;

GPtrArray *accounts_load(void);                 /* Account*; free with g_ptr_array_unref */
gboolean accounts_save(GPtrArray *list, GError **err);
Account *account_new(Provider p);
Account *account_copy(const Account *a);
void account_free(Account *a);
Account *account_find(GPtrArray *list, const char *id);
const char *provider_name(Provider p);           /* "iCloud" */
/* The servers each provider keeps calendars and contacts on (NULL for Other). */
const char *provider_caldav(Provider p);
const char *provider_carddav(Provider p);
/* Where to make the app password, in a sentence (NULL for Other). */
const char *provider_help(Provider p);

/* Passwords. In the desktop's keyring (Secret Service, through libsecret) when the
 * program was built with it and a keyring is running; otherwise in
 * ~/.config/g4linux/account-passwords, a file only its owner can read, which is not
 * encrypted. password_where() says which, in words for the settings window. */
char *password_get(const char *account_id);
gboolean password_set(const char *account_id, const char *password, GError **err);
void password_forget(const char *account_id);
const char *password_where(void);

/* ---- Talking to a server: http.c ---- */

typedef enum { DAV_CALDAV, DAV_CARDDAV } DavKind;

#define DAV_ERROR (dav_error_quark())
GQuark dav_error_quark(void);
typedef enum {
	DAV_ERR_AUTH,           /* the server turned down the user name or password */
	DAV_ERR_CONFLICT,       /* it changed on the server since we last looked (412) */
	DAV_ERR_NOT_FOUND,
	DAV_ERR_INSECURE,       /* it would have sent the password without encryption */
	DAV_ERR_PROTOCOL,       /* an answer we couldn't understand */
	DAV_ERR_SERVER,         /* another HTTP error */
	DAV_ERR_NONE_FOUND      /* signed in, but no calendars or address books */
} DavErrorCode;

typedef struct DavClient DavClient;

typedef struct {
	char *href;             /* its absolute URL */
	char *name;             /* displayname, or NULL */
	char *color;            /* "#RRGGBB", or NULL */
	char *ctag;             /* changes whenever anything in it does, or NULL */
	gboolean readonly;
	gboolean events, todos; /* (CalDAV) what it can hold */
} DavCollection;

/* A client for one account, for one thread at a time. */
DavClient *dav_client_new(const Account *a, const char *password);
void dav_client_free(DavClient *c);
void dav_collection_free(DavCollection *c);

/* The person's calendars or address books (DavCollection*). */
GPtrArray *dav_discover(DavClient *c, DavKind kind, GError **err);
/* One collection's own details (to see whether its ctag changed), or NULL. */
DavCollection *dav_collection_info(DavClient *c, const char *href, GError **err);
/* What's in a collection: href (as the server wrote it) -> etag. */
GHashTable *dav_list(DavClient *c, const char *coll, GError **err);
/* Fetch items, many at a time. fn is called for each with its href, etag and data. */
typedef void (*DavItemFunc)(const char *href, const char *etag, const char *data, gsize len, gpointer user);
gboolean dav_fetch(DavClient *c, DavKind kind, const char *coll, GPtrArray *hrefs,
		   DavItemFunc fn, gpointer user, GError **err);
/* Write one item. if_match: its etag (NULL with create: only if it isn't there yet).
 * The new etag, if the server says (it needn't), goes in *etag. */
gboolean dav_put(DavClient *c, const char *href, const char *ctype, const char *data, gsize len,
		 const char *if_match, gboolean create, char **etag, GError **err);
gboolean dav_delete(DavClient *c, const char *href, const char *if_match, GError **err);
/* Make a calendar in the account's calendar home; its URL in *href. */
gboolean dav_make_calendar(DavClient *c, const char *name, const char *color, char **href, GError **err);
/* Rename or recolour a collection. */
gboolean dav_set_props(DavClient *c, const char *href, const char *name, const char *color, GError **err);
/* An absolute URL for href, relative to the collection base. */
char *dav_resolve(const char *base, const char *href);

/* ---- Sync: sync.c ---- */

typedef struct {
	DavKind kind;
	const char *component;  /* CalDAV: "VEVENT" (Calendar) or "VTODO" (for Reminders) */
	char *root;             /* the vdir root this program keeps */
} SyncTarget;

typedef struct {
	GPtrArray *changed;     /* folders whose items, name or colour changed (char*) */
	GPtrArray *removed;     /* folders taken away (the server no longer has them) */
	GHashTable *errors;     /* account id -> what went wrong, in a sentence */
	int fetched, sent, deleted;
} SyncResult;

typedef void (*SyncDone)(SyncResult *r, gpointer user);

/* Sync every account the target is used for (or just one, by id), in a thread; done
 * is called in the main loop afterwards. force: look even where nothing seems changed. */
void sync_start(const SyncTarget *t, const char *account_id, gboolean force, SyncDone done, gpointer user);
/* The same, waiting for it (for the daemon and --sync). */
SyncResult *sync_now(const SyncTarget *t, const char *account_id, gboolean force);
void sync_result_free(SyncResult *r);
gboolean sync_running(void);

/* The vdir roots: ~/.local/share/g4linux/calendars, or .../contacts. */
char *vdir_root(DavKind kind);

/* Collections in a vdir root. */
typedef struct {
	char *dir;              /* its folder */
	char *name, *color;
	char *account;          /* NULL: On My Mac */
	char *href;
	gboolean readonly;
	gboolean deleted;       /* deleted here; the server will be told at the next sync */
} VdirInfo;

/* What a folder is: its name, colour and account. */
VdirInfo *vdir_info(const char *dir);
void vdir_info_free(VdirInfo *i);
/* Folders under root (VdirInfo*), sorted by name; deleted ones left out. */
GPtrArray *vdir_list(const char *root);
/* A new local folder (account NULL) or one to be made on the account at the next sync. */
char *vdir_create(const char *root, const char *account, const char *name, const char *color, GError **err);
gboolean vdir_set_name(const char *dir, const char *name, const char *color, GError **err);
/* Delete a collection: at once if it's local; if it's an account's, at the next sync. */
gboolean vdir_delete(const char *dir, GError **err);
/* Remove the folders of an account from this computer (the server keeps them). */
void vdir_forget_account(const char *root, const char *account_id);
/* A safe file name for an item with this UID. */
char *vdir_item_name(const char *uid, const char *ext);
/* Write an item's file safely (a new file, then renamed over the old one). */
gboolean vdir_write(const char *path, const char *data, gsize len, GError **err);

/* ---- The Accounts pane: accounts-ui.c (GTK) ---- */

#ifdef GTK_MAJOR_VERSION
/* The pane for a settings window. kind: which of the account's services this program
 * offers to turn on; changed: called after an account is added, changed or removed. */
GtkWidget *accounts_pane_new(DavKind kind, void (*changed)(const char *account_id, gpointer user), gpointer user);
/* Add an account, from a menu or the pane: the provider chooser, then the details. */
void accounts_add_dialog(GtkWindow *parent, DavKind kind, void (*changed)(const char *account_id, gpointer user), gpointer user);
#endif
