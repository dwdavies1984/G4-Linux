/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Pictures: G4 Linux's picture viewer, after the Mac's.
 *
 * One process shows every window: the first g4-pictures stays running, and each later
 * one passes its command line to it over D-Bus and exits, so a picture opened from
 * Files appears at once instead of after GTK has started again.
 *
 * A G4 is slow at decoding big photos, so a picture is decoded only as big as the
 * screen (a JPEG decodes at a half, a quarter or an eighth of its size much faster),
 * and in full only when it is zoomed in past that. The pictures either side are
 * decoded in the background while one is looked at, and the last few are kept. */
#pragma once

#include <gtk/gtk.h>

#define PICS_APP_ID "org.g4linux.Pictures"
#define PICS_VERSION "1.0"

extern GtkApplication *pics_app;
extern gint64 pics_started;       /* G4_PICTURES_TIMING=1 shows how long things take */

/* ---- Decoding: loader.c ---- */

/* A picture, decoded and upright (its camera's orientation applied). */
typedef struct {
	int refs;
	char *path;
	gint64 mtime;
	int box;                    /* decoded to fit this square; 0: in full */
	GdkPixbuf *pixbuf;          /* as decoded (until made into surface) */
	cairo_surface_t *surface;   /* the picture, or a smaller copy of a big one, ready to draw */
	int sw, sh;                 /* its size */
	cairo_surface_t *fit;       /* scaled to fit a space fit_w x fit_h, if asked for */
	int fit_w, fit_h;
	GdkPixbufAnimation *anim;   /* a moving picture's frames (and no surface) */
	int width, height;          /* the picture's own size, upright */
	gboolean reduced;           /* pixbuf is smaller than width x height */
} Pic;

Pic *pic_ref(Pic *p);
void pic_unref(Pic *p);

/* Called in the main loop when the picture at PATH is ready (P NULL and ERROR set if
 * it can't be opened). P belongs to the caller only if it takes a reference. */
typedef void (*PicReady)(const char *path, Pic *p, const char *error, gpointer data);

/* BOX: the square to decode to fit; FIT_W x FIT_H: the space it will be shown in, to
 * scale it for in the background as well (0 x 0: not). */
Pic *pic_cached(const char *path, int box);     /* a new reference, or NULL */
void pic_request(const char *path, int box, int fit_w, int fit_h, PicReady ready, gpointer data);
void pic_preload(const char *path, int box, int fit_w, int fit_h);
void pic_hint_fit(const char *path, int box, int fit_w, int fit_h);
void pic_forget(const char *path);
/* In full, for zooming in: a GTask, so it can be cancelled. */
void pic_load_full(const char *path, GCancellable *c, GAsyncReadyCallback cb, gpointer data);
Pic *pic_load_full_finish(GAsyncResult *r, GError **error);
/* In full and turned QUARTERS quarter turns clockwise, now (for copying and saving). */
GdkPixbuf *pic_decode_now(const char *path, int quarters, GError **error);

/* Thumbnails, shared with Files through ~/.cache/thumbnails. */
#define THUMB_W 104
#define THUMB_H 78
typedef void (*ThumbReady)(guint owner, const char *path, GdkPixbuf *thumb);
void thumbs_init(ThumbReady ready);
void thumb_request(guint owner, const char *path);
void owner_alive(guint owner, gboolean alive);

/* Which files are pictures (by name, as fast as listing a folder). */
gboolean is_picture_name(const char *name);
gboolean is_picture_type(const char *mime);

/* Camera details: pairs of label and value, or NULL. */
GPtrArray *exif_read(const char *path);

/* ---- The picture on show: view.c ---- */

typedef struct View View;

enum { VIEW_CHANGED, VIEW_WANT_FULL, VIEW_DOUBLE_CLICK, VIEW_MENU, VIEW_MOTION };
typedef void (*ViewEvent)(int what, GdkEvent *e, gpointer data);

View *view_new(ViewEvent ev, gpointer data);
GtkWidget *view_widget(View *v);
void view_show(View *v, Pic *p, int quarters);
void view_placeholder(View *v, GdkPixbuf *thumb, int width, int height);
void view_message(View *v, const char *text);
void view_set_full(View *v, Pic *full);
gboolean view_wants_full(View *v);
const char *view_path(View *v);
void view_picture_size(View *v, int *w, int *h);
void view_zoom_in(View *v);
void view_zoom_out(View *v);
void view_fit(View *v);
void view_actual(View *v);
gboolean view_is_fit(View *v);
double view_scale(View *v);
void view_turn(View *v, int quarters);
int view_turns(View *v);
void view_set_dark(View *v, gboolean dark);

/* ---- Windows: window.c ---- */

typedef struct {
	gboolean sidebar, info;
	int slide_seconds;
} Settings;

extern Settings settings;
void settings_load(void);
void settings_save(void);

void pics_startup(void);
/* A window for FILES (GFile *): one picture shows its folder; several, just those. */
void pics_open(GPtrArray *files, gboolean fullscreen, gboolean slideshow, gboolean markup);
void pics_open_dialog(GtkWindow *parent);
gboolean pics_has_windows(void);
