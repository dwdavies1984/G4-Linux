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
	int tab_width;
	int width, height;      /* new windows' size */
} Settings;

extern Settings settings;
void settings_load(void);
void settings_save(void);

/* ---- Windows: window.c ---- */

extern GtkApplication *text_app;
extern gint64 text_started;     /* G4_TEXT_TIMING=1 shows the time to the first window */

void text_startup(void);
void text_new_window(void);
void text_quit(void);           /* Quit: ask about unsaved changes, close all, end */
void text_open(GFile *file);
