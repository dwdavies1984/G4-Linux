/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Books: G4 Linux's e-book reader, as Catalina's Books (g4-books).
 *
 * EPUBs (and PDFs, opened in Pictures) in ~/Books: a library of their covers, Reading
 * Now, and a reader that lays the books out itself, with Pango: an EPUB is a zip of
 * XHTML files (libarchive reads it, libxml2's forgiving HTML parser reads them), and
 * the text is set in the reader's own type, justified, page by page. No web engine:
 * WebKitGTK took 210 MB and a third of a second on a fast PC for one chapter; this
 * takes a few MB, and a G4 turns its pages at once.
 */
#ifndef G4_BOOKS_H
#define G4_BOOKS_H

#define _GNU_SOURCE
#include <gtk/gtk.h>

/* ---- An EPUB: what's in it (epub.c) ---- */

typedef struct {
	char *title, *href;   /* href: a chapter in the archive, with a #fragment perhaps */
	int level;
} TocEntry;

typedef struct {
	char *path;           /* the .epub */
	char *title, *author, *id, *language;
	char *cover;          /* the cover picture's name in the archive (or NULL) */
	GPtrArray *spine;     /* char*: the chapters' names in the archive, in reading order */
	GArray *sizes;        /* gsize: each chapter's length (for how far through you are) */
	gsize total;
	GPtrArray *toc;       /* TocEntry* */
	GHashTable *files;    /* name -> GBytes: the text files (chapters, the OPF, CSS), read once */
	GHashTable *pictures; /* name -> packed size (w << 16 | h): each picture's, from its header */
} EBook;

EBook *epub_open(const char *path, gboolean whole, GError **error);  /* whole: every chapter's text too */
void epub_free(EBook *b);
GBytes *epub_read(EBook *b, const char *name);          /* a file in it (a picture: read now) */
char *epub_resolve(const char *base, const char *href);  /* href relative to the file base, decoded */
GdkPixbuf *epub_cover(const char *path, int height);     /* the cover, height pixels high (or NULL) */

/* ---- Laying a book out (render.c) ---- */

enum { THEME_WHITE, THEME_SEPIA, THEME_GRAY, THEME_NIGHT, N_THEMES };

typedef struct {
	char *font;           /* a family: "P052" (Palatino), "C059"… */
	int size;             /* the text's size in pixels */
	int theme;
	gboolean justify;
} Look;

typedef struct Layouter Layouter;

/* Where in the book: a chapter, a block in it, and a character in that block. */
typedef struct {
	int chapter, block, offset;
} Place;

Layouter *lay_new(EBook *b, PangoContext *ctx);
void lay_free(Layouter *l);
void lay_set_look(Layouter *l, const Look *look);
void lay_set_page(Layouter *l, int width, int height);   /* the text's box on a page */
void lay_set_theme(Layouter *l, int theme);
int lay_pages(Layouter *l, int chapter);                  /* all its pages (laid out now if need be) */
gboolean lay_has_page(Layouter *l, int chapter, int page);  /* laid out only as far as that page */
gboolean lay_chapter_done(Layouter *l, int chapter);
int lay_page_of(Layouter *l, Place p);                    /* the page of a chapter it's on */
Place lay_page_place(Layouter *l, int chapter, int page);
void lay_draw_page(Layouter *l, cairo_t *cr, int chapter, int page, double x, double y);
int lay_chapter_of(Layouter *l, const char *href, int *block);   /* a link's chapter (-1: none) */
int lay_first_page(Layouter *l, int chapter);             /* its first page's number in the book (-1: not known yet) */
int lay_total_pages(Layouter *l);                         /* -1 until every chapter is laid out */
gboolean lay_step(Layouter *l);                           /* lay out one more chapter; FALSE: all done */
const char *lay_section_title(Layouter *l, Place p);   /* its contents entry, for the top of a page */
void lay_theme_colours(int theme, double bg[3], double fg[3]);
double lay_progress(Layouter *l, Place p);                /* 0 to 1 */

/* ---- Saved: where each book is, its bookmarks, and the reader's look ---- */

void state_load(void);
void state_save(void);
gboolean state_place(const char *key, Place *p);
void state_set_place(const char *key, Place p, double progress);
double state_progress(const char *key);
gint64 state_opened(const char *key);
GArray *state_bookmarks(const char *key);                 /* Place */
void state_set_bookmarks(const char *key, GArray *marks);
Look *state_look(void);
gboolean state_scrolling(void);
void state_set_scrolling(gboolean on);
void state_look_changed(void);

/* ---- The windows ---- */

extern GtkApplication *app;
extern gint64 started;   /* (when the program started, for G4_BOOKS_TIMING) */
void library_show(void);
void books_menus_install(void);   /* the menu bar's menus (library.c), once */
void library_refresh(void);
void reader_open(const char *path);
void reader_close_all(void);
GtkWidget *glyph_new(const char *name, int size);
void add_class(GtkWidget *w, const char *cls);
char *book_key(const char *path, EBook *b);      /* what a book's saved place is under */

#endif
