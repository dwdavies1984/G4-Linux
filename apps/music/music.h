/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Music: G4 Linux's music player and internet radio. Shared declarations for its parts:
 *
 *   main.c     the window: toolbar, sidebar, the pages, settings, menus, keys
 *   library.c  finding songs, reading their tags, the index kept between runs,
 *              album covers, play counts and playlists
 *   player.c   playing (GStreamer's playbin), the queue, shuffle and repeat
 *   panel.c    the now-playing panel in the middle of the toolbar, and its glyph buttons
 *   grid.c     the Albums grid, and album artwork at the sizes shown (kept on disk at the
 *              grid's size, decoded when it comes into view)
 *   pages.c    an album's page, the Artists page
 *   views.c    the song tables
 *   covers.c   Covers: the albums in perspective, drawn with OpenGL 1.x through GLX
 *              (or with cairo, in strips, when there is no hardware GL)
 *   radio.c    the radio stations by genre
 *   online.c   album details and artwork from MusicBrainz and the Cover Art Archive
 *   cd.c       audio CDs: finding one, playing it, importing it
 *   mpris.c    MPRIS 2 on the session bus, for media keys and the like
 */
#pragma once
#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <gst/gst.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <string.h>

#define APP_NAME "Music"
#define APP_ID "org.g4linux.Music"
#define USER_AGENT "G4LinuxMusic/1 ( https://g4linux.com )"

typedef struct Album Album;

typedef struct Track {
	int ref;
	char *path;              /* a file, or cdda://N for a CD's track */
	char *title, *artist, *album, *album_artist, *genre, *composer;
	int number, disc, year;
	int length;              /* seconds */
	gint64 mtime, size, dmtime, added, last_played;
	int plays;
	char *k_title, *k_artist, *k_album, *k_genre;   /* sort keys */
	char *hay;               /* lower-case words, for search */
	char *akey;              /* which album it belongs to */
	Album *alb;
} Track;

struct Album {
	char *key, *title, *artist, *genre;
	char *k_sort;
	int year;
	GPtrArray *tracks;       /* Track*, in disc and track order (not owned) */
	char *cover;             /* the cached cover's file, or NULL */
	int length;
};

typedef struct {
	char *name;
	GPtrArray *paths;        /* char* */
} Playlist;

typedef struct {
	char *name, *url, *fallback, *codec, *comment, *genre, *uuid;
	int bitrate;
} Station;

/* ---- main.c ---- */
extern GtkWidget *app_window;
extern GKeyFile *settings;
extern char *library_override;     /* --library DIR */
void save_settings(void);
void ui_now_playing_changed(void);  /* the track or station changed */
void ui_state_changed(void);        /* playing / paused / stopped */
void ui_library_changed(void);      /* the library was (re)loaded */
void ui_status(const char *text);   /* a message in the now-playing panel for a while; NULL: none */
void ui_play_album(Album *a, int first);
void ui_show_error(const char *primary, const char *secondary);
void ui_cd_changed(void);
void ui_refresh_rows(void);
Track *ui_selected_track(void);
GPtrArray *ui_selected_tracks(void); /* Track*, not owned */
Album *ui_selected_album(void);
void ui_select_view(const char *view);
void ui_set_cover_for_album(Album *a);
cairo_surface_t *ui_icon(const char *kind, int size, double r, double g, double b);
double ui_monotonic(void);
void ui_open_album(Album *a);       /* its page */
void ui_album_menu(Album *a, GdkEvent *e);
void ui_song_menu(GtkWidget *list, GdkEvent *e);
void ui_shuffle_toggle(void);
void ui_back(void);                 /* from an album's page */
void ui_shuffle_album(Album *a);
void ui_repeat_next(void);

/* ---- library.c ---- */
extern GPtrArray *lib_tracks;      /* Track*, owned (one ref each) */
extern GPtrArray *lib_albums;      /* Album*, owned, sorted */
extern GPtrArray *lib_playlists;   /* Playlist* */
extern guint lib_generation;       /* changes when the albums are made again (old Album* gone) */
extern gboolean lib_scanning;
extern gboolean lib_loaded;
Track *track_ref(Track *t);
void track_unref(Track *t);
Track *track_new_from_file(const char *path);
void lib_init(void);
void lib_scan(void);               /* look again at the folders (in the background) */
GStrv lib_folders(void);           /* the folders searched, the Music folder first */
Track *lib_find(const char *path);
void lib_played(Track *t);
void lib_save_stats(void);
void lib_save_playlists(void);
Playlist *playlist_new(const char *name);
void playlist_add(Playlist *p, Track *t);
GPtrArray *lib_recent(void);
GPtrArray *lib_most_played(void);
GPtrArray *lib_playlist_tracks(Playlist *p);
GPtrArray *lib_albums_of(GPtrArray *tracks);
GPtrArray *lib_recent_albums(guint max);
char *lib_cache_dir(void);
char *lib_data_dir(void);
char *lib_cover_file(const char *akey);
void lib_cover_found(const char *akey, const char *how);
char *lib_album_key(const char *album_artist, const char *album, const char *dir);
gboolean lib_is_audio(const char *name);
gboolean lib_save_cover_jpeg(GdkPixbuf *src, const char *file);
GdkPixbuf *lib_square(GdkPixbuf *src, int size);
char *fold(const char *s);
char *sort_key(const char *s);

/* ---- player.c ---- */
typedef enum { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE } Repeat;
extern Track *player_track;        /* what plays (or is paused), or NULL */
extern Station *player_station;    /* a radio station playing, or NULL */
extern char *player_stream_title;  /* the song a station says it plays */
extern gboolean player_playing, player_paused;
extern gboolean player_shuffle;
extern Repeat player_repeat;
void player_init(void);
void player_play_list(GPtrArray *tracks, int index);
void player_play_station(const Station *s);
void player_toggle(void);
void player_stop(void);
void player_next(void);
void player_previous(void);
void player_seek(double seconds);
gboolean player_position(double *pos, double *len);
void player_set_volume(double v);  /* 0..1 */
double player_get_volume(void);
void player_set_shuffle(gboolean on);
void player_set_repeat(Repeat r);
void player_library_changed(void);
gboolean player_have(const char *element);
GPtrArray *player_up_next(guint max);
void player_shutdown(void);

/* ---- panel.c ---- */
GtkWidget *panel_new(void);
void panel_update(void);
void panel_tick(void);
void panel_message(const char *text);   /* NULL: none */
GtkWidget *glyph_button_new(const char *glyph, int size, void (*clicked)(void));
void glyph_button_set_glyph(GtkWidget *b, const char *glyph);
void glyph_draw(cairo_t *cr, const char *g, double cx, double cy, double s);
gboolean ui_dark(GtkWidget *w);
void ui_colour(GtkWidget *w, const char *name, GdkRGBA *out, guint32 fallback);

/* ---- grid.c ---- */
GtkWidget *grid_new(void);                       /* a scrolled window */
void grid_set(GtkWidget *grid, GPtrArray *albums);
void grid_cover_changed(GtkWidget *grid, Album *a);
Album *grid_selected(GtkWidget *grid);
GtkWidget *grid_area(GtkWidget *grid);
void grid_show(GtkWidget *grid, Album *a);
void grid_measure(GtkWidget *grid);              /* G4_MUSIC_MEASURE: time a scroll from top to bottom */
cairo_surface_t *art_surface(Album *a, int size);   /* decoded now, kept for a while; NULL: no artwork */
void art_forget(Album *a);
GtkWidget *art_view_new(int size);               /* an album's artwork, drawn */
void art_view_set(GtkWidget *v, Album *a);
void art_placeholder(cairo_t *cr, GtkWidget *w, double x, double y, double size);

/* ---- pages.c ---- */
GtkWidget *album_page_new(void);
void album_page_set(GtkWidget *page, Album *a, const char *back);
Album *album_page_album(GtkWidget *page);
GtkWidget *album_page_list(GtkWidget *page);
void album_page_select(GtkWidget *page, Track *t);
GtkWidget *artists_page_new(void);
void artists_page_set(GtkWidget *page, GPtrArray *tracks);
GtkWidget *artists_page_focus_list(GtkWidget *page);   /* the song list last clicked, or NULL */
Album *artists_page_album(GtkWidget *page);
void pages_cover_changed(Album *a);
void pages_refresh_rows(void);
char *nice_length(gint64 secs);                  /* "48 minutes", "3.6 hours" */

/* ---- views.c ---- */
GtkWidget *songs_view_new(gboolean album_columns);
GtkWidget *songs_view_new_album(void);           /* #, name, (artist), time; no headings */
void songs_view_show_artist(GtkWidget *view, gboolean on);
void songs_view_set(GtkWidget *view, GPtrArray *tracks);
GPtrArray *songs_view_tracks(GtkWidget *view);   /* in the order shown */
void songs_view_select_track(GtkWidget *view, Track *t);

/* ---- covers.c ---- */
GtkWidget *covers_new(void);
void covers_set(GtkWidget *covers, GPtrArray *albums);
void covers_cover_changed(GtkWidget *covers, Album *a);
void covers_show_album(GtkWidget *covers, Album *a);
Album *covers_centre(GtkWidget *covers);
gboolean covers_key(GtkWidget *covers, GdkEventKey *e);
GtkWidget *covers_song_list(GtkWidget *covers);

/* ---- radio.c ---- */
GtkWidget *radio_view_new(void);
void radio_filter(GtkWidget *view, const char *text);
void radio_show_playing(GtkWidget *view);
const Station *radio_find(const char *name);
int radio_count(void);

/* ---- online.c ---- */
void online_init(void);
gboolean online_enabled(void);
void online_want_cover(Album *a);
void online_get_album_info(Album *a);
void online_get_artwork(Album *a);
void online_cd_lookup(const char *discid, int tracks);
SoupSession *online_session(void);

/* ---- cd.c ---- */
typedef struct {
	char *discid, *title, *artist, *genre;
	int year, ntracks;
	int first;                 /* the first audio track's number */
	GPtrArray *tracks;         /* Track* (cdda://N), owned */
	gboolean looked_up;
} AudioCD;
extern AudioCD *cd_now;
void cd_init(void);
GtkWidget *cd_view_new(void);
void cd_view_refresh(void);
void cd_import(void);
void cd_eject(void);
gboolean cd_importing(void);
void cd_info_found(const char *title, const char *artist, int year, GStrv titles, const char *release);

/* ---- mpris.c ---- */
void mpris_init(void);
void mpris_changed(void);
void mpris_seeked(double pos);
