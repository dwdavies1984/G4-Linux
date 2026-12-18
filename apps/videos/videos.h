/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Videos: G4 Linux's video player, in the spirit of macOS 10.15's QuickTime Player, and a
 * library window in the spirit of its TV app.
 *
 *   main.c      the program: windows for files, the library, --thumbnail, the self-test
 *   engine.c    mpv (libmpv's render API): options chosen for a G4, drawing with OpenGL
 *               where there's real 3D, else mpv's software renderer into the window
 *   player.c    a player window: just the video; on hover, the title in a strip at the
 *               top and the controls floating at the bottom
 *   library.c   the library window: Continue Watching, Recently Added, and every video in
 *               ~/Videos and the screen recordings on the Desktop
 *   thumbs.c    thumbnails in the freedesktop.org cache that Files and Photos use, made
 *               by ffmpegthumbnailer if it's there, else by mpv (g4-videos --thumbnail)
 *   store.c     where you stopped in each, and what the library knows of each file
 */
#ifndef G4_VIDEOS_H
#define G4_VIDEOS_H

#define _GNU_SOURCE
#include <gtk/gtk.h>

#define VIDEOS_VERSION "1.0"
#define VIDEOS_APP_ID "org.g4linux.Videos"

extern GtkApplication *app;
extern gint64 timing_from;

/* ---- The engine (engine.c) ---- */

typedef struct Engine Engine;
typedef struct {
	void (*ready)(gpointer u, int w, int h, gboolean audio_only);   /* the file's open */
	void (*state)(gpointer u);                                       /* paused, ended, volume... */
	void (*failed)(gpointer u, const char *why);
} EngineCalls;

Engine *engine_new(const char *path, double start, const EngineCalls *calls, gpointer u);
GtkWidget *engine_widget(Engine *e);         /* the video, drawn */
void engine_free(Engine *e);
void engine_toggle(Engine *e);
void engine_set_paused(Engine *e, gboolean paused);
gboolean engine_paused(Engine *e);
gboolean engine_ended(Engine *e);
void engine_seek(Engine *e, double to, gboolean relative);
double engine_position(Engine *e);           /* seconds */
double engine_duration(Engine *e);
void engine_set_volume(Engine *e, double v);  /* 0 to 100 */
double engine_volume(Engine *e);
void engine_set_mute(Engine *e, gboolean m);
gboolean engine_muted(Engine *e);
const char *engine_renderer(Engine *e);      /* "XVideo", "X11", "OpenGL" or "software" */
char *engine_stats(Engine *e);               /* frames shown, dropped... */
const char *engine_title(Engine *e);         /* the file's own title, if it says one */

/* What's offered to choose among: audio and subtitle tracks, chapters, a DVD's titles,
 * the playlist. */
typedef struct {
	gint64 id;             /* tracks: mpv's id; the others: the index */
	char *label;
	gboolean selected;
} Choice;
void choice_free(Choice *c);
GPtrArray *engine_tracks(Engine *e, const char *type);   /* "audio" or "sub" */
void engine_set_track(Engine *e, const char *type, gint64 id);   /* 0: none */
void engine_add_subtitle(Engine *e, const char *file);
GPtrArray *engine_chapters(Engine *e);
void engine_set_chapter(Engine *e, int i);
void engine_step_chapter(Engine *e, int d);
GPtrArray *engine_titles(Engine *e);         /* a DVD's titles */
void engine_set_title(Engine *e, int i);
GPtrArray *engine_playlist(Engine *e);
int engine_playlist_count(Engine *e);
void engine_playlist_go(Engine *e, int i);
void engine_playlist_step(Engine *e, int d);
const char *engine_playing_path(Engine *e);  /* the playlist's current file */
char *engine_chosen_words(Engine *e);        /* (the tests') */
gboolean is_url(const char *path);
gboolean is_playlist_name(const char *name);

/* ---- Discs in the drive (disc.c) ---- */

enum { DISC_NONE, DISC_DVD, DISC_CD };
typedef struct {
	char *dev;
	int kind;
	char *label;
} Disc;
GPtrArray *disc_list(void);                  /* Disc: what the drives hold */
void disc_free(Disc *d);
char *disc_title(const char *dev);

/* ---- Players (player.c) ---- */

void player_open(const char *path);         /* a file, folder, playlist, DVD, cdda://DEVICE or URL */
void open_location_dialog(GtkWindow *parent);
void open_folder_dialog(GtkWindow *parent);
int players_open(void);

/* ---- The library (library.c) ---- */

void library_show(void);
void videos_menus_install(void);   /* the menu bar's menus (library.c), once */
void library_refresh(void);
gboolean library_shown(void);
void new_screen_recording(void);
void open_file_dialog(GtkWindow *parent);

/* ---- Thumbnails (thumbs.c) ---- */

void thumbs_init(void);
/* The thumbnail for a video, from the cache, at most px wide (NULL: asked for; ready
 * calls back when it's made). */
GdkPixbuf *thumbs_get(const char *path, gint64 mtime, int px);
extern void (*thumbs_ready)(const char *path);
void thumbs_want(const char *path, gint64 mtime);
char *thumbs_cache_file(const char *path, gboolean large);
int thumbnail_main(const char *in, const char *out, int size);   /* --thumbnail */
gboolean thumbs_save(GdkPixbuf *pb, const char *file, const char *uri, gint64 mtime);

/* ---- What's remembered (store.c) ---- */

typedef struct {
	char *path;
	gint64 mtime, size;
	double duration;       /* 0: not yet known */
	int w, h;
	gboolean audio_only;
	double position;       /* where you stopped (0: the start) */
	gint64 watched;        /* when, last */
	gboolean finished;
} Video;

void video_free(Video *v);
void store_load(void);
Video *store_get(const char *path);          /* known: the store's own (don't free) */
void store_seen(const char *path, gint64 mtime, gint64 size);
void store_set_info(const char *path, double duration, int w, int h, gboolean audio_only);
void store_set_position(const char *path, double position, double duration);
double store_resume_at(const char *path);   /* where to start: 0, or where you stopped */
void store_save(void);
GPtrArray *store_all(void);                  /* Video*, the store's own */
char *store_info_file(void);

/* ---- Settings: ~/.config/g4linux/videos.ini ---- */

/* How the video's shown (engine.c): Automatic is XVideo where the X server has it, else
 * software. */
enum { OUT_AUTO, OUT_XV, OUT_SW, OUT_GL };

typedef struct {
	int output;            /* OUT_... */
	double volume;
	int lib_w, lib_h;
	char **recent;         /* Open Location's last few addresses */
} VSettings;
extern VSettings vset;
void vset_load(void);
void vset_save(void);

char *time_words(double secs, gboolean long_form);   /* "1:02:03", "4:05" */
gboolean is_video_name(const char *name);
gboolean is_dvd(const char *path);           /* a disc, or a folder with VIDEO_TS */
gboolean is_audio_name(const char *name);

#endif
