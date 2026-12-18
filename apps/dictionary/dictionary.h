/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Dictionary (g4-dictionary): G4 Linux's dictionary and thesaurus, after the Mac's. */
#pragma once
#include <gtk/gtk.h>
#include "wn.h"

enum { SCOPE_ALL, SCOPE_DICTIONARY, SCOPE_THESAURUS };

extern GtkApplication *app;
extern gint64 started;     /* (when it started: G4_DICTIONARY_TIMING prints the time to the first entry) */

/* settings (~/.config/g4linux/dictionary.conf) */
extern int text_size;     /* the definitions' size, in points */
extern int scope;         /* SCOPE_* */
void settings_save(void);

/* main.c */
void add_class(GtkWidget *w, const char *cls);

/* entry.c: an entry written into a text view; its words are links */
void entry_show(GtkTextView *v, WnEntry *e, int scope, int size, int most);
void entry_message(GtkTextView *v, const char *title, const char *text, int size);
void entry_links(GtkTextView *v, void (*go)(GtkTextView *v, const char *word, gpointer data), gpointer data);

/* window.c */
GtkWidget *dictionary_window(const char *word);   /* a window, on a word (or none) */
void dictionary_restyle(void);                     /* the text size or scope changed */

/* lookup.c: Look Up, a small panel by the pointer with a word's meaning */
void look_up(const char *text);                   /* (NULL: the selection, wherever it is) */
