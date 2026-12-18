/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Text: G4 Linux's text editor, in the spirit of the Mac's: one window per document,
 * plain text in a pleasant font, and nothing in the way.
 *
 * One process draws every window: the first g4-text becomes it, and each later
 * g4-text hands its files over D-Bus and exits, so a document opens at once rather
 * than after starting GTK afresh (a second on a G4). */
#pragma once

#include <gtk/gtk.h>
#include <gtksourceview/gtksource.h>

#define TEXT_APP_ID "org.g4linux.Text"
#define TEXT_VERSION "1.0"

/* ---- Files: doc.c ---- */

/* The text encodings Text reads and writes. */
typedef enum {
	ENC_AUTO = -1,          /* file_load: work it out */
	ENC_UTF8 = 0,
	ENC_WIN_LATIN1,         /* ISO-8859-1, with Windows' additions (Windows-1252) */
	ENC_MAC_ROMAN,          /* the classic Mac's */
	ENC_UTF16LE,
	ENC_UTF16BE,
	ENC_COUNT
} Enc;

typedef enum { EOL_LF, EOL_CRLF, EOL_CR, EOL_COUNT } Eol;

/* How a file is written: kept as it was read, so saving changes only the text. */
typedef struct {
	Enc enc;
	gboolean bom;           /* it began with a byte-order mark */
	Eol eol;
} Format;

/* The file's text, in UTF-8 with \n line ends, or NULL and an error. */
char *file_load(const char *path, Enc force, gsize *len, Format *fmt, GError **error);
/* Write the text (UTF-8, \n line ends) to the file in the format. A character the
 * encoding has no room for is G_CONVERT_ERROR_ILLEGAL_SEQUENCE. */
gboolean file_save(const char *path, const char *text, gsize len, const Format *fmt, GError **error);
const char *enc_name(Enc e);    /* "Western (Mac Roman)" */
const char *enc_short(Enc e);   /* "Mac Roman" */
const char *eol_name(Eol e);    /* "Windows (CRLF)" */
const char *eol_short(Eol e);   /* "CRLF" */

/* ---- Settings: settings.c, kept in ~/.config/g4linux/text.ini ---- */

#define DEFAULT_SIZE 12

typedef struct {
	char *font;             /* the family; "" for the desktop's own */
	char *mono_font;        /* the fixed-width one */
	int font_size;          /* points */
	gboolean mono;          /* use the fixed-width font */
	gboolean wrap, line_numbers, colours;
	gboolean rich;          /* new documents are rich text, as TextEdit's are */
	int tab_width;
	int width, height;      /* new windows' size */
} Settings;

extern Settings settings;
void settings_load(void);
void settings_save(void);

/* ---- Rich text: rich.c (fonts, sizes, styles, colours, alignment, spacing, indents and
 * lists on a document's text, read and written as RTF; the format bar and the ruler) ---- */

typedef struct Rich Rich;

/* A rich document's view: its tags, the format bar and the ruler (rich_bar, rich_ruler, for
 * the window to place). changed(data) is called when the formatting changes. */
Rich *rich_new(GtkTextView *view, void (*changed)(gpointer), gpointer data);
GtkWidget *rich_bar(Rich *r);
GtkWidget *rich_ruler(Rich *r);
/* Done with it: plain, to take the formatting off and the bar and ruler away (Make Plain
 * Text); otherwise the window has gone. */
void rich_free(Rich *r, gboolean plain);
/* Is it RTF? By its first bytes, or with none read, its name. */
gboolean rich_is_rtf(const char *path, const char *head, gsize len);
gboolean rich_load(Rich *r, const char *data, gsize len, GError **error);
char *rich_save(Rich *r, gsize *len);
/* "bold", "italic", "underline", "strikethrough", "bigger", "smaller" (on the selection, or
 * what's typed next), "left", "centre", "right", "justify", "bullets", "numbers", "no-list"
 * (on the selection's paragraphs) */
void rich_command(Rich *r, const char *what);
void rich_set_font(Rich *r, const char *family, double size);
gboolean rich_key(Rich *r, GdkEventKey *e);       /* Return in a list */

/* ---- Windows: window.c ---- */

extern GtkApplication *text_app;
extern gint64 text_started;     /* G4_TEXT_TIMING=1 shows the time to the first window */

void text_startup(void);
void text_new_window(void);
void text_quit(void);           /* Quit: ask about unsaved changes, close all, end */
void text_open(GFile *file);
