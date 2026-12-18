/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Notes: G4 Linux's notes, in the spirit of the Mac's: folders, a list of notes, and the
 * note itself, with titles, headings, lists, checklists and pictures.
 *
 * Everything is kept on the Mac itself, in one SQLite file in
 * ~/.local/share/g4linux/notes (pictures beside it), and saved as you type. */
#pragma once

#include <gtk/gtk.h>

#define NOTES_APP_ID "org.g4linux.Notes"
#define NOTES_VERSION "1.0"

/* ---- Storage: store.c ---- */

#define FOLDER_NOTES 1          /* the folder every new account starts with */
#define FOLDER_DELETED (-1)     /* Recently Deleted: not a real folder */

typedef struct {
	gint64 id;
	char *name;
	int count;
} Folder;

typedef struct {
	gint64 id, folder;
	char *title, *snippet;
	char *picture;          /* the first picture's name, or NULL */
	gboolean pinned;
	gint64 created, modified, deleted;      /* seconds since 1970; deleted is 0 if not */
} NoteInfo;

typedef enum { SORT_EDITED, SORT_CREATED, SORT_TITLE } Sort;

gboolean store_open(GError **error);
void store_close(void);
const char *store_dir(void);                    /* ~/.local/share/g4linux/notes */
char *store_picture_path(const char *name);     /* a picture as it was given */
char *store_picture_view_path(const char *name);        /* the copy shown in the note */

GPtrArray *store_folders(void);                 /* Folder*, with their counts */
int store_deleted_count(void);
gint64 store_folder_new(const char *name);
void store_folder_rename(gint64 id, const char *name);
void store_folder_delete(gint64 id);            /* its notes go to Recently Deleted */
char *store_folder_name(gint64 id);

/* The notes of a folder (or FOLDER_DELETED), pinned first, in the order asked; with
 * search, the notes of every folder that have the words. */
GPtrArray *store_notes(gint64 folder, const char *search, Sort sort);
NoteInfo *store_note_info(gint64 id);
gint64 store_note_new(gint64 folder);
char *store_note_body(gint64 id);
/* Save a note: its body (editor.c's format), its words for searching, the title and
 * the line under it for the list, and the names of its pictures. */
void store_note_save(gint64 id, const char *body, const char *plain, const char *title, const char *snippet,
		     GPtrArray *pictures);
void store_note_pin(gint64 id, gboolean pinned);
void store_note_move(gint64 id, gint64 folder);
void store_note_trash(gint64 id);
void store_note_restore(gint64 id);
void store_note_destroy(gint64 id);
void store_tidy(void);          /* Recently Deleted after 30 days, and pictures no note has */
void folder_free(Folder *f);
void note_info_free(NoteInfo *n);

/* ---- The note's text: editor.c ---- */

typedef enum {
	P_BODY, P_TITLE, P_HEADING, P_SUBHEADING, P_MONO,
	P_BULLET, P_DASH, P_NUMBER, P_CHECK,
	P_COUNT
} Para;

#define P_IS_LIST(p) ((p) >= P_BULLET)

enum { F_BOLD = 1, F_ITALIC = 2, F_UNDERLINE = 4, F_STRIKE = 8 };

GtkWidget *editor_new(void);
/* Show a note (its body, as stored; "" or NULL for a new one). */
void editor_load(GtkWidget *view, const char *body);
/* The note as stored, and its words, title, the line under it and pictures (char*). */
char *editor_save(GtkWidget *view, char **plain, char **title, char **snippet, GPtrArray *pictures);
void editor_set_para(GtkWidget *view, Para p);          /* the lines the selection touches */
Para editor_get_para(GtkWidget *view);                  /* the line the cursor is on */
void editor_toggle_checklist(GtkWidget *view);
void editor_toggle_checked(GtkWidget *view);
void editor_toggle_inline(GtkWidget *view, int flag);
void editor_indent(GtkWidget *view, int by);
gboolean editor_insert_picture(GtkWidget *view, const char *file, GError **error);
void editor_insert_pixbuf(GtkWidget *view, GdkPixbuf *pixbuf);
void editor_insert_table(GtkWidget *view);              /* two by two, on a line of its own */
gboolean editor_can_undo(GtkWidget *view);
gboolean editor_can_redo(GtkWidget *view);
void editor_undo(GtkWidget *view);
void editor_redo(GtkWidget *view);
/* A stored body as plain text, or as a web page with its pictures in it. */
char *export_text(const char *body);
char *export_html(const char *body, const char *title);
char *export_markup(const char *body);       /* Pango's markup, for printing */
/* A picture's small copy for the list of notes, or NULL. */
GdkPixbuf *picture_thumbnail(const char *name, int size);

/* ---- The window: window.c ---- */

extern GtkApplication *notes_app;

void notes_startup(void);
void notes_activate(void);
void notes_new_note(void);
void notes_shutdown(void);
void notes_quit(void);
