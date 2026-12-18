/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Photos: G4 Linux's photo library, as macOS 10.15's Photos, made light enough for a G4.
 *
 * The pictures stay where they are, in ~/Pictures and its folders; an index of them
 * (SQLite, ~/.local/share/g4linux/photos/library.db) holds what's slow to find out
 * again: when each was taken (EXIF), its camera, size and place, and what's ours alone:
 * favourites, albums and imports.
 *
 *   main.c     the program: options, the self-test
 *   db.c       the index: the library, favourites, albums, imports, what's in the Trash
 *   exif.c     a JPEG's EXIF (both byte orders), its size; PNG's and others' sizes
 *   scan.c     keeping the index in step with ~/Pictures: a thread, in the background
 *   thumbs.c   thumbnails: the freedesktop.org cache (~/.cache/thumbnails), shared with
 *              Files; made in a thread at idle priority, what's on screen first; JPEGs
 *              decoded at a fraction of their size by libjpeg
 *   grid.c     the photo grid, drawn (Years, Months, Days, All Photos, albums...)
 *   viewer.c   one photo, the whole window; the slideshow
 *   import.c   Import: from a camera's card or a phone (a DCIM folder), new ones only
 *   rotate.c   turning a photo without loss (jpegtran), as Files does
 *   window.c   the window: toolbar, sidebar, views
 */
#ifndef G4_PHOTOS_H
#define G4_PHOTOS_H

#define _GNU_SOURCE
#include <gtk/gtk.h>

#define PHOTOS_VERSION "1.0"
#define PHOTOS_APP_ID "org.g4linux.Photos"

/* ---- A photo ---- */

/* Held by every list it's in (the library, what the grid shows, the viewer's...):
 * photo_ref to hold one, photo_free to let it go; the last lets it go. */
typedef struct {
	int ref;
	gint64 id;             /* its row in the index (0: not in the library, e.g. on a card) */
	char *path;
	gint64 mtime, size;
	gint64 taken;          /* when it was taken (EXIF), else when last changed: seconds since 1970 */
	int w, h;              /* its size as shown (turned upright) */
	guint8 orient;         /* EXIF orientation, 1 to 8 (0: none) */
	guint8 fav : 1, dupe : 1, chosen : 1;
	gint64 import_id;      /* the import it came in (0: none) */
	char *trash;           /* Recently Deleted: its name in the Trash */
	gint64 deleted;        /* ...and when */
} Photo;

Photo *photo_new(void);
Photo *photo_ref(Photo *p);
void photo_free(Photo *p);
const char *photo_name(const Photo *p);   /* its file's name */

/* ---- EXIF and sizes (exif.c) ---- */

typedef struct {
	gint64 taken;          /* 0: not said */
	int w, h;              /* the stored size (before orientation) */
	int orient;            /* 0: not said */
	gint64 orient_at;      /* where its value is in the file (for turning), and */
	gboolean orient_be;    /* in which byte order */
	char make[48], model[64], lens[64];
	double exposure;       /* seconds */
	double fnumber, focal;
	int iso;
	gboolean has_gps;
	double lat, lon, alt;
} Exif;

gboolean exif_read(const char *path, Exif *x);              /* what a picture's head says */
gboolean exif_parse_tiff(const guint8 *t, gsize n, Exif *x, gint64 base);   /* (for the self-test) */
gboolean image_is_picture(const char *name);                 /* by its name's ending */
char *exif_exposure_words(double s);                         /* "1/250 s" */
char *exif_place_words(double lat, double lon);              /* "36.8485° S, 174.7633° E" */
int orient_turned_left(int o);

/* ---- The index (db.c) ---- */

gboolean db_open(GError **err);
void db_close(void);
char *db_path(void);
GPtrArray *db_library(void);                 /* every photo not deleted, oldest first */
GPtrArray *db_deleted(void);                 /* Recently Deleted, newest first */
void db_set_favourite(gint64 id, gboolean on);
void db_set_deleted(gint64 id, const char *trash_name, gint64 when);   /* NULL: back again */
void db_forget(gint64 id);
void db_update_after_turn(Photo *p);

typedef struct {
	gint64 id;
	char *name;
	int count;
	gint64 key_photo;
} Album;
GPtrArray *db_albums(void);
gint64 db_album_new(const char *name);
void db_album_rename(gint64 id, const char *name);
void db_album_delete(gint64 id);
void db_album_add(gint64 album, gint64 photo);
void db_album_remove(gint64 album, gint64 photo);
GArray *db_album_photos(gint64 album);       /* photo ids, in the album's order */
void album_free(Album *a);

typedef struct {
	gint64 id, time;
	char *source;
	int count;
} Import;
GPtrArray *db_imports(void);
void import_free(Import *i);

/* The threads' own connections (db.h has what they do with them). */
typedef struct Db Db;
Db *db_thread_open(void);
void db_thread_close(Db *d);
void db_begin(Db *d);
void db_commit(Db *d);
GHashTable *db_known(Db *d);                 /* path -> Known, every photo indexed */
void db_put(Db *d, const char *path, gint64 mtime, gint64 size, const Exif *x);
void db_drop(Db *d, const char *path);
int db_count(void);

/* ---- Keeping it in step (scan.c) ---- */

void scan_start(void);                       /* (again: once the last has finished) */
gboolean scan_running(void);
const char *library_root(void);              /* ~/Pictures */
void index_finished(void);                   /* (main.c: --index's end) */

/* ---- Thumbnails (thumbs.c) ---- */

typedef enum { T_CROP, T_FIT } TMode;
void thumbs_init(void);
/* The picture for a tile w x h: ready, or NULL (asked for: thumbs_ready is called when
 * it is). Only those asked for since the last thumbs_frame stay. */
cairo_surface_t *thumbs_get(const Photo *p, int w, int h, TMode mode, gboolean soon);
void thumbs_frame(void);
void thumbs_surface_size(cairo_surface_t *s, int *w, int *h);
void thumbs_set_window(GdkWindow *w);
extern void (*thumbs_ready)(void);
GdkPixbuf *thumbs_load_now(const Photo *p, int px);        /* from the cache only */
void thumbs_forget_photo(const Photo *p);                   /* changed: make it again */
void thumbs_background(GPtrArray *photos);                  /* make the cache's, at idle */
int thumbs_pending(void);
void thumbs_bench(GPtrArray *photos, int n);
char *thumbs_cache_file(const char *path, gboolean large);  /* (for the self-test) */
/* A picture at a size to fit w x h (0: its own), upright: JPEGs by libjpeg's scaling. */
GdkPixbuf *picture_load(const char *path, int orient, int w, int h);
cairo_surface_t *surface_from_pixbuf_rgb(GdkPixbuf *pb);   /* (any thread) */

/* ---- The grid (grid.c) ---- */

typedef enum { G_YEARS, G_MONTHS, G_DAYS, G_ALL, G_FIT, G_IMPORTS, G_SOURCE } GridStyle;
typedef struct Grid Grid;
Grid *grid_new(void);
GtkWidget *grid_widget(Grid *g);
/* What it shows: the photos (not its own: the caller keeps them), how, and a header. */
void grid_set(Grid *g, GPtrArray *photos, GridStyle style, const char *title, const char *subtitle);
void grid_set_zoom(Grid *g, double z);       /* 0 to 1 */
void grid_scroll_to_end(Grid *g);
void grid_scroll_to_photo(Grid *g, const Photo *p);
void grid_scroll_to_time(Grid *g, gint64 t);
GPtrArray *grid_selection(Grid *g);          /* chosen photos (the caller frees the array) */
void grid_select_none(Grid *g);
void grid_redraw(Grid *g);
void grid_set_links(Grid *g, const char *const *links);     /* header links: "Slideshow"... */
void grid_set_imports(Grid *g, GPtrArray *imports);          /* G_IMPORTS' sections */
void grid_select_these(Grid *g, GPtrArray *these);
void grid_focus(Grid *g);
GridStyle grid_style(Grid *g);
gboolean grid_at_end(Grid *g);
const Photo *grid_top_photo(Grid *g);
void grid_scroll_to_photo_top(Grid *g, const Photo *p);
int grid_index_of(Grid *g, const Photo *p);
/* Signals (callbacks). */
typedef struct {
	void (*open)(Grid *g, Photo *p);              /* double-click, Return */
	void (*picked)(Grid *g, gint64 t, GridStyle from);   /* Years/Months: a year or month */
	void (*changed)(Grid *g);                     /* the selection */
	void (*menu)(Grid *g, GdkEventButton *e);     /* right-click */
	void (*link)(Grid *g, int which);
	void (*key)(Grid *g, GdkEventKey *e);
} GridCalls;
void grid_set_calls(Grid *g, const GridCalls *c);

/* ---- One photo; slideshow (viewer.c) ---- */

GtkWidget *viewer_new(void);
void viewer_show(GPtrArray *photos, guint index);
Photo *viewer_photo(void);
void viewer_step(int d);
void viewer_reload(void);
void slideshow_start(GPtrArray *photos, guint from);

/* ---- Import (import.c) ---- */

GtkWidget *import_page(void);
void import_open(const char *folder);        /* a card's (or any) folder */
GPtrArray *import_cards(void);               /* mounted folders with a DCIM: char* */
void import_watch(void (*changed)(void));

/* ---- Turning (rotate.c) ---- */

gboolean rotate_left(Photo *p, GError **err);
gboolean rotate_file(const char *path, GError **err);       /* (any thread) */
gboolean can_rotate(const Photo *p);

/* ---- The window (window.c) ---- */

extern GtkApplication *app;
extern GtkWidget *main_window;
extern gint64 timing_from;
void window_new(void);
void window_library_changed(void);           /* the index has more, or less */
void window_progress(int done, int total);   /* the scanner's (total 0: done) */
void window_show_photo(Photo *p);
void window_after_import(gint64 import_id);
void window_back_to_grid(void);
void window_toast(const char *text);
gboolean window_dark(void);
GPtrArray *window_library(void);
Photo *library_find(gint64 id);
void window_set_viewer_buttons(void);
void window_import(const char *folder);

/* Settings: ~/.config/g4linux/photos.ini */
typedef struct {
	int width, height;
	int view;              /* G_YEARS... G_ALL */
	double zoom_all, zoom_days;
	gboolean sidebar;
} PSettings;
extern PSettings pset;
void pset_load(void);
void pset_save(void);

/* Colours, from the theme (main.c). */
void theme_rgb(const char *name, double rgb[3]);

#endif
