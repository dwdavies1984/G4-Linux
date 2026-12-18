/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Contacts: G4 Linux's address book, in the spirit of the Mac's (macOS 10.15's): groups
 * down the side, the people in the middle with search above them, and the card, with
 * its picture, name, company, phones, emails, addresses, birthday and notes, changed
 * in place with Edit.
 *
 *   main.c      starting: the window, or --show, --emails (for Mail), --import, --sync
 *   vcard.c     reading and writing vCards (3.0 and 4.0), keeping every line the card
 *               had, even those Contacts doesn't show
 *   store.c     the address books and cards (~/.local/share/g4linux/contacts), groups,
 *               searching, importing and exporting .vcf files
 *   window.c    the window: groups, the list, keys, menus, sync
 *   card.c      the card: shown, and edited
 *   prefs.c     the settings window: General and Accounts
 *
 * Each address book is a folder of .vcf files, one card each (the vdir layout, as
 * Calendar's: see ../dav/dav.h), kept in step with iCloud, Fastmail or another CardDAV
 * server when it belongs to an account.
 *
 * For Mail and other programs: the address books are the folders under
 * ~/.local/share/g4linux/contacts, each holding a "displayname" file and one vCard per
 * .vcf file (3.0 or 4.0; EMAIL lines for addresses, FN for the name). Or run
 *   g4-contacts --emails [WORDS]
 * for "Name <address>" lines, one per address, of everyone matching the words.
 */
#pragma once
#define _GNU_SOURCE
#include <gtk/gtk.h>
#include "../dav/dav.h"

#define CONTACTS_APP_ID "org.g4linux.Contacts"
#define CONTACTS_VERSION "1.0"

/* ---- vCards: vcard.c ---- */

typedef struct {
	char *group;            /* "item1", or NULL */
	char *name;             /* upper case: "TEL" */
	GPtrArray *params;      /* char*, as written: "TYPE=CELL", "PREF=1" */
	char *value;            /* as written (escaped) */
} VProp;

typedef struct {
	GPtrArray *props;       /* VProp*, in order (BEGIN, END and VERSION not among them) */
	char *version;          /* "3.0", "4.0" (2.1 is read, and written back as 3.0) */
} VCard;

GPtrArray *vcard_parse(const char *text);       /* VCard*, every card in the text */
char *vcard_write(VCard *c);
VCard *vcard_new(const char *version);
void vcard_free(VCard *c);
VCard *vcard_copy(VCard *c);
VProp *vprop_new(const char *name, const char *value);
void vprop_free(VProp *p);
VProp *vcard_get(VCard *c, const char *name);   /* the first */
void vcard_remove(VCard *c, const char *name);  /* every one of them (and their labels) */
void vcard_add(VCard *c, VProp *p);
char *vprop_text(VProp *p);                     /* the value, unescaped */
void vprop_set_text(VProp *p, const char *text);
char **vprop_parts(VProp *p);                   /* a structured value (N, ADR), unescaped */
void vprop_set_parts(VProp *p, const char *const *parts, int n);
gboolean vprop_has_type(VProp *p, const char *type);
void vprop_add_type(VProp *p, const char *type);
const char *vprop_param(VProp *p, const char *key);     /* "ENCODING" -> "b" */
char *vcard_text(VCard *c, const char *name);   /* the first one's text, or NULL */
/* An Apple label for a property in a group (item1.X-ABLabel), or NULL. */
char *vcard_label(VCard *c, VProp *p);
void vcard_set_label(VCard *c, VProp *p, const char *label);

/* ---- Cards and address books: store.c ---- */

typedef struct Book Book;
typedef struct Contact Contact;

struct Book {
	char *dir, *id, *name;
	char *account;          /* NULL: On My Mac */
	gboolean readonly;
	GPtrArray *cards;       /* Contact* (owned): people and groups */
};

/* One phone, email, address or web page. */
typedef struct {
	char *label;            /* "mobile", "home", "work", or the person's own */
	char *value;            /* the number, email, web page; for addresses unused */
	char *parts[7];         /* an address: PO box, extended, street, city, region, postcode, country */
} Field;

typedef enum { F_PHONE, F_EMAIL, F_ADDRESS, F_URL, F_KINDS } FieldKind;

struct Contact {
	Book *book;
	char *file;
	VCard *card;
	char *uid;
	char *first, *last, *middle, *prefix, *suffix, *nickname;
	char *org, *dept, *job;
	char *note, *bday;      /* bday: "YYYY-MM-DD", or "--MM-DD" with no year */
	gboolean company;       /* shown by its company's name */
	gboolean group;         /* a group card */
	char *group_name;
	GPtrArray *fields[F_KINDS];     /* Field* */
	GPtrArray *members;     /* a group's: the UIDs of its people */
	char *sort_key, *hay;   /* for sorting and searching */
	char *display;          /* the name to show */
	gint64 mtime, size;     /* its file's, when read */
	GdkPixbuf *photo;       /* its picture, once decoded */
	gboolean photo_tried;
};

extern GPtrArray *books;                /* Book*, accounts' first, then On My Mac */
extern int sort_by_first;               /* sort by first name rather than last */
extern int first_name_last;             /* show "Last First" */

void store_init(void);
void store_load(void);
void store_rescan(void);                /* books added or taken away, cards changed */
void store_reload_book(Book *b);
Book *store_book_for_dir(const char *dir);
Book *store_default_book(void);
gboolean book_writable(Book *b);
Contact *contact_find(const char *uid);
Contact *contact_new(Book *b, gboolean company);
Contact *group_new(Book *b, const char *name);
/* Write the card's fields back into its vCard, then to its file. */
gboolean contact_save(Contact *c, GError **err);
gboolean contact_delete(Contact *c, GError **err);
void contact_refresh(Contact *c);       /* the fields again from the vCard */
void field_free(Field *f);
Field *field_new(const char *label, const char *value);
/* The people in a group, or everyone in a book (b NULL: every book), matching words. */
GPtrArray *store_people(Book *b, Contact *group, const char *words);
GPtrArray *store_groups(Book *b);       /* Contact*, by name */
void group_add(Contact *g, Contact *c);
void group_remove(Contact *g, Contact *c);
gboolean group_has(Contact *g, Contact *c);
GdkPixbuf *contact_photo(Contact *c, int size);   /* NULL if none */
gboolean contact_set_photo(Contact *c, const char *path, GError **err);
void contact_clear_photo(Contact *c);
char *contact_initials(Contact *c);
int import_vcf(const char *path, Book *into, GError **err);
gboolean export_vcf(GPtrArray *cards, const char *path, GError **err);
void store_watch(void (*changed)(void));
/* The labels Contacts offers for each kind of field. */
const char *const *field_labels(FieldKind k);

/* ---- The window: window.c ---- */

extern GtkApplication *app;
extern GtkWidget *main_window;
void window_new(void);
void window_refresh(void);              /* the list again (and the card) */
void window_show(Contact *c);           /* select a card */
void window_status(const char *msg, gboolean error);
void window_sync(gboolean force);
void window_import(const char *path);
void window_open_vcf(GFile *f);
void window_new_contact(gboolean company);
void window_new_group(void);
void window_reload_books(void);
gboolean window_is_dark(void);
GtkWidget *window_add_menu(void);      /* the card's + button: New Contact, New Group */
GtkWidget *window_more_menu(void);     /* Import, Export, Settings... */

/* ---- The card: card.c ---- */

GtkWidget *card_new(void);
void card_show(Contact *c);             /* NULL: none */
void card_edit(gboolean on);            /* Edit, or Done */
gboolean card_editing(void);
Contact *card_contact(void);
void card_forget(Contact *c);           /* it's going away */

/* ---- Settings: prefs.c ---- */

void prefs_load(void);
void prefs_save(void);
void prefs_open(GtkWindow *parent, int page);
