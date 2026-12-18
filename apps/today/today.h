/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Today (g4-today): Notification Center's Today view, as Catalina's. A panel of frosted
 * glass slides in from the right under the menu bar, the height of the screen above the
 * Dock: Today and Notifications along the top, Night Shift and Do Not Disturb, the date
 * in large type with a line about the day, then the widgets: Calendar (today's events
 * on a timeline), Reminders (due today, or late, with a tick to complete them), Weather
 * (MET Norway's forecast) and World Clock. Edit chooses and orders them.
 *
 *   main.c      starting: --toggle, --show, --hide (the menu bar's button), --daemon
 *   panel.c     the panel: its glass, the tabs, the switches, the date, edit, sliding
 *   glass.c     frosted glass: the wallpaper behind the panel, blurred once and cached
 *   widgets.c   the Calendar, Reminders and World Clock widgets, and the Weather card
 *   weather.c   the forecast: fetched from api.met.no only while the panel is open, at
 *               most every 30 minutes, and kept in ~/.cache/g4linux
 *   notes.c     the Notifications tab: today's and yesterday's, from the menu bar's
 *               history (~/.cache/g4linux/notifications.jsonl)
 *   places.c    cities: where each time zone's city is, for the weather and the clocks
 *   settings.c  ~/.config/g4linux/today.ini
 *
 * Do Not Disturb is ~/.config/g4linux/do-not-disturb, holding when it ends (seconds
 * since 1970): the menu bar shows no banners until then. Night Shift is the night tint
 * of System Settings' Displays (~/.config/g4linux/displays, [Night Tint] mode), which
 * g4-settingsd applies as the file changes.
 *
 * When it's closed it does nothing at all: no timers, no files watched, nothing fetched.
 */
#pragma once
#define _GNU_SOURCE
#include <gtk/gtk.h>

#define TODAY_APP_ID "org.g4linux.Today"
#define TODAY_VERSION "1.0"
#define PANEL_W 340

/* ---- Places: places.c ---- */

typedef struct {
	const char *name;       /* "Auckland" */
	const char *tzid;       /* "Pacific/Auckland" */
	double lat, lon;
} Place;

extern const Place places[];
extern const int n_places;
const Place *place_named(const char *name);
const Place *place_for_zone(const char *tzid);  /* the zone's city, or Auckland */
char *local_tzid(void);                         /* this Mac's zone: "Pacific/Auckland" */

/* ---- Settings: settings.c ---- */

typedef enum { W_CALENDAR, W_REMINDERS, W_WEATHER, W_CLOCK, W_COUNT } WidgetKind;

typedef struct {
	WidgetKind order[W_COUNT];
	gboolean shown[W_COUNT];
	char *weather_place;    /* NULL: where the time zone says */
	gboolean fahrenheit;
	char *clocks[4];        /* the World Clock's cities */
} TodaySettings;

extern TodaySettings tset;
void tset_load(void);
void tset_save(void);
const char *widget_name(WidgetKind k);
const char *widget_key(WidgetKind k);

/* ---- The day's things ---- */

typedef struct {
	gint64 start, end;
	gboolean allday;
	char *title, *place, *calendar;
	guint32 color;
} TEvent;

typedef struct {
	char *path, *title, *list;
	gint64 due;
	gboolean due_time, done, late;
	guint32 color;
} TReminder;

/* Today's events, from Calendar's helper (or g4-calendar --list): done is called in
 * the main loop with a GPtrArray of TEvent* (owned by the caller of done: it's freed
 * after). */
void events_fetch(void (*done)(GPtrArray *events, gpointer user), gpointer user);
void tevent_free(TEvent *e);
GPtrArray *reminders_due(void);         /* TReminder*: due today or late, not done */
gboolean reminder_set_done(TReminder *r, gboolean done);
void treminder_free(TReminder *r);

/* ---- The forecast: weather.c ---- */

typedef struct {
	gboolean have;
	char *place;
	double now, high, low;
	char *symbol;           /* MET's: "partlycloudy_day" */
	int nhours;
	struct { gint64 t; double temp; char *symbol; } hours[6];
	gint64 fetched;
} Weather;

/* Read the cached forecast; fetch a new one if it's 30 minutes old (only call while
 * the panel's open). done (may be NULL) when a new one comes. */
void weather_update(void (*done)(void));
const Weather *weather_now(void);
const char *weather_words(const char *symbol);  /* "Partly cloudy" */
const char *weather_icon(const char *symbol);   /* an icon name */
char *temp_words(double c);                      /* "18°" in the units chosen */
void weather_forget(void);                       /* the place changed */

/* ---- The panel: panel.c ---- */

extern GtkApplication *app;
void panel_build(void);
void panel_show(void);
void panel_hide(void);
void panel_toggle(void);
gboolean panel_shown(void);
void panel_tab(int notifications);
void panel_refresh(void);               /* the day's things again */
gboolean panel_dark(void);
void panel_regrab(void);                /* after a popup of ours closes */
extern gboolean keep_running;           /* --daemon: stay when closed */
extern gint64 timing_from;              /* G4_TODAY_TIMING: when the asking began */

/* ---- Glass: glass.c ---- */

/* The wallpaper behind (x, y, w, h), frosted: from the cache when it's the same picture. */
cairo_surface_t *glass_get(int x, int y, int w, int h);

/* ---- Widgets: widgets.c ---- */

GtkWidget *widget_card(WidgetKind k);   /* a card, filled by widgets_update */
void widgets_update(GPtrArray *events, GPtrArray *reminders);
void widgets_tick(void);                /* the minute changed: clocks, the line for now */
void widgets_reset(void);               /* the cards are about to be made again */
GtkWidget *card_new(const char *icon, const char *title, GtkWidget **body);
char *clock_text(gint64 t, gboolean compact);   /* "9:30 am" (or 24-hour, as the menu bar) */

/* ---- Notifications: notes.c ---- */

GtkWidget *notes_view(void);
void notes_update(void);
char *notes_path(void);
