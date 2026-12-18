/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Font Book (g4-fontbook): G4 Linux's fonts, after the Mac's Font Book. */
#pragma once
#include <gtk/gtk.h>
#include <fontconfig/fontconfig.h>

typedef struct Family Family;

typedef struct {
	char *style, *file, *fullname, *postscript, *format;
	int index;                 /* its number in a collection file (.ttc) */
	int weight, slant, width;
	gboolean user;             /* in your own fonts (~/.local/share/fonts), which you may remove */
	gboolean disabled;         /* turned off (see fonts.c) */
	gboolean mono, english;
	FcPattern *pat;
	PangoFontDescription *desc;   /* to draw it with */
	GPtrArray *also;           /* char*: the same face in other files (a Type 1 copy of an OpenType font), not shown */
	Family *family;
} Face;

struct Family {
	char *name;
	GPtrArray *faces;          /* Face*: regular first, then by weight */
	gboolean user, mono, english;
	int off;                   /* how many of its faces are turned off */
};

enum { COL_ALL, COL_COMPUTER, COL_USER, COL_ENGLISH, COL_MONO, COL_N };
extern const char *const collection_names[COL_N];
/* Your own collections (fonts.c): numbered from COL_N, in the order made; kept in
 * ~/.config/g4linux/font-collections */
int collections_count(void);
const char *collection_name(int c);             /* any collection's name */
int collection_new(void);                       /* "New Collection" (2, 3...): its number */
gboolean collection_has(int c, const char *family);
void collection_add(int c, const char *family);
void collection_remove(int c, const char *family);
void collection_rename(int c, const char *name);
void collection_delete(int c);

extern GtkApplication *app;
extern gint64 started;     /* (G4_FONTBOOK_TIMING: the time to the first sample, printed) */
void add_class(GtkWidget *w, const char *cls);

/* fonts.c: the fonts fontconfig knows, and changes to them */
GPtrArray *fonts_families(void);               /* Family*, by name */
gboolean fonts_in(Family *f, int collection);
int fonts_count(int collection);
Family *fonts_find(const char *family);
gboolean fonts_protected(Family *f, char **why); /* used by G4 Linux itself: never turned off */
void fonts_set_enabled(Family *f, Face *only, gboolean on);
gboolean fonts_remove(Family *f, char **err);  /* (your own fonts) to the Trash */
/* Copy font files into your fonts; done(ok) when fontconfig knows them. *bad: those that weren't fonts. */
void fonts_install(char **paths, void (*done)(gpointer data), gpointer data, char **bad);
Family *fonts_preview_file(const char *path);  /* a file's fonts, not installed, to look at */
gboolean fonts_file_installed(const char *path);
void fonts_changed(void (*cb)(void));           /* told when the list changes */
GArray *face_chars(Face *f);                    /* gunichar: the characters it has */
char *face_sfnt_name(Face *f, int id);          /* from the font's own name table (0 copyright, 9 designer...) */
char *face_languages(Face *f);                  /* "English, French, German..." */

/* preview.c: drawing a family or face */
GtkWidget *sample_new(void);
void sample_set(GtkWidget *w, Family *f, Face *face, int size);
GtkWidget *repertoire_new(void);
void repertoire_set(GtkWidget *w, Face *face, int size);

/* window.c */
GtkWidget *fontbook_window(void);
GtkWidget *file_window(const char *path);       /* a font file opened: look at it, and install it */
