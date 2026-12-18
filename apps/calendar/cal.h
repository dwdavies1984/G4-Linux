/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Calendar: G4 Linux's calendar, in the spirit of the Mac's (macOS 10.15's): Day, Week,
 * Month and Year, calendars with colours down the side, events made by dragging, alerts,
 * and calendars kept in step with iCloud, Fastmail and other CalDAV servers.
 *
 *   main.c      starting: the window, or --daemon, --sync, --import, --list
 *   settings.c  its settings (~/.config/g4linux/calendar.ini)
 *   time.c      time zones and dates: the zone events are shown in, iCalendar's times
 *               in seconds, and times and dates in words
 *   store.c     the calendars and their events: reading the folders (with an index, so a
 *               calendar of thousands opens quickly), writing, deleting, undo
 *   recur.c     repeating events: their occurrences in a stretch of time, and changing
 *               one occurrence, or this and those after it
 *   birthdays.c the Birthdays calendar, from Contacts' cards
 *   grid.c      Day and Week: the hours, events drawn on them, dragging to make and move
 *   month.c     Month
 *   year.c      Year, and the little month in the sidebar
 *   window.c    the window: toolbar, sidebar, title, search, keys
 *   editor.c    the event's popover: title, place, times, repeat, alert, calendar, notes
 *   prefs.c     the settings window: General, Accounts, Alerts, Advanced
 *   io.c        importing and exporting .ics files
 *   daemon.c    g4-calendar --daemon: alerts through the notification service, and
 *               syncing in the background
 *
 * Events live in ~/.local/share/g4linux/calendars, a folder per calendar and an .ics
 * file per event (the vdir layout: see ../dav/dav.h). Times are kept as seconds since
 * 1970 (UTC) and shown in one time zone, Pacific/Auckland unless the system or the
 * settings say otherwise.
 */
#pragma once
#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <libical/ical.h>
#include "../dav/dav.h"

#define CAL_APP_ID "org.g4linux.Calendar"
#define CAL_VERSION "1.0"
#define ALERTS_BUS_NAME "org.g4linux.CalendarAlerts"
#define DAY (24 * 3600)

/* ---- Settings: settings.c ---- */

typedef enum { VIEW_DAY, VIEW_WEEK, VIEW_MONTH, VIEW_YEAR, VIEW_COUNT } ViewKind;

typedef struct {
	ViewKind view;
	gboolean sidebar;
	int week_start;         /* 0 Sunday ... 6 Saturday; -1: the locale's */
	int days;               /* in Week: 7, or 5 (Monday to Friday) */
	int day_start, day_end; /* hours: where the day is scrolled to, and the working day */
	int hours_shown;        /* hours on screen at a time in Day and Week */
	char *default_cal;      /* the folder new events go in, or NULL: the first */
	gboolean birthdays;     /* show the Birthdays calendar */
	char *tz;               /* the zone to show events in; NULL: the system's */
	int time24;             /* -1 the locale's, 0 12-hour, 1 24-hour */
	gboolean week_numbers;
	int alert_event;        /* minutes before (-1 none) for new events */
	int alert_allday;       /* minutes from the day's start (-1 none; -900: 9 am the day before) */
	int alert_birthday;
	int width, height;
	GHashTable *hidden;     /* calendars unticked (folder names, "birthdays") */
} Settings;

extern Settings settings;
void settings_load(void);
void settings_save(void);
int first_weekday(void);        /* the setting, or the locale's */
gboolean use_24h(void);

/* ---- Time: time.c ---- */

extern GTimeZone *disp_tz;              /* the zone events are shown in */
extern char *disp_tzid;                 /* its name: "Pacific/Auckland" */

void time_init(void);
char *system_tzid(void);
GDateTime *local_dt(gint64 t);          /* t in the display zone */
gint64 day_start(int y, int m, int d);  /* midnight (or the day's first moment) */
gint64 day_floor(gint64 t);             /* the start of t's day */
gint64 add_days(gint64 t, int n);       /* the same time of day, n days on */
gint64 add_months(gint64 t, int n);
void ymd(gint64 t, int *y, int *m, int *d);
int weekday(gint64 t);                  /* 0 Sunday */
int minute_of_day(gint64 t);
int days_in_month(int y, int m);
gint64 week_start_of(gint64 t);
gint64 day_at(gint64 day, int minutes); /* that day at a wall-clock time (minutes from midnight) */
int day_diff(gint64 a, gint64 b);       /* days from a's day to b's */
int iso_week(gint64 t);

/* iCalendar times. A time in a property (DTSTART, DTEND, RECURRENCE-ID, EXDATE...)
 * in seconds: its TZID found in the system's zones (or the file's VTIMEZONE, or
 * Windows' names); floating times are in the display zone; dates are midnights. */
gint64 prop_time(icalproperty *p, icalcomponent *root);
gint64 ical_time(struct icaltimetype t, const char *tzid, icalcomponent *root);
/* Seconds back to a property's value: in the display zone with its TZID, or a date. */
void set_prop_time(icalproperty *p, gint64 t, gboolean date);
icalproperty *new_time_prop(icalproperty_kind kind, gint64 t, gboolean date);
/* A wall time in a zone (named, or the property's), for repeating in local time. */
typedef struct {
	GTimeZone *gtz;         /* from the system's zones, or UTC */
	icaltimezone *itz;      /* or the file's VTIMEZONE */
} Zone;
Zone prop_zone(icalproperty *p, icalcomponent *root);
gint64 wall_to_unix(struct icaltimetype t, const Zone *z);
struct icaltimetype unix_to_wall(gint64 t, const Zone *z, gboolean date);
void zone_clear(Zone *z);
/* Make sure root has a VTIMEZONE for the display zone (for servers and other programs). */
void ensure_vtimezone(icalcomponent *root);

/* Words. */
char *fmt_time(gint64 t);               /* "9 am", "9:30 am", "21:30" */
char *fmt_time_full(gint64 t);          /* "9:00 am" */
char *fmt_hour(int h);                  /* "9 am", "Noon", "09:00" */
char *fmt_date(gint64 t);               /* "Thu 17 December 2026" */
char *fmt_date_short(gint64 t);         /* "17/12/2026" */
char *fmt_span(gint64 start, gint64 end, gboolean allday);   /* "Thu 17 Dec 2026, 2 pm to 4:45 pm" */
gboolean parse_date(const char *s, int *y, int *m, int *d);
gboolean parse_time(const char *s, int *minutes);
const char *month_name(int m);          /* 1..12: "December" */
const char *month_abbr(int m);
const char *day_name(int wd);           /* 0 Sunday */
const char *day_abbr(int wd);

/* ---- Calendars and events: store.c ---- */

typedef struct Calendar Calendar;
typedef struct Event Event;

struct Calendar {
	char *dir;              /* its folder (NULL for Birthdays) */
	char *id;               /* the folder's name: how settings name it */
	char *name;
	guint32 color;          /* 0xRRGGBB */
	char *account;          /* the account's id, or NULL: On My Mac */
	gboolean readonly;
	gboolean birthdays;
	gboolean visible;
	GPtrArray *events;      /* Event* (owned) */
	GHashTable *by_file;    /* file name -> Event* */
	gboolean index_dirty;   /* its index (in ~/.cache) needs writing */
};

struct Event {
	Calendar *cal;
	char *file;             /* its file in cal->dir */
	char *uid;
	char *summary, *location, *notes;
	gboolean allday;
	gint64 start, end;      /* all-day: midnights in the display zone, end not included */
	gboolean recurs;        /* repeats (or has occurrences changed on their own) */
	gboolean alarm;
	gint64 last;            /* a repeating event's last start; G_MAXINT64 if it goes on */
	icalcomponent *root;    /* its VCALENDAR: kept for repeating events, read when needed */
	gint64 mtime, size;     /* its file's, when read */
	gboolean floating;      /* its times have no zone (shown in the display zone's) */
	int bday_y, bday_m, bday_d;     /* the Birthdays calendar's: year 0 if not known */
};

/* One showing of an event. */
typedef struct {
	Event *ev;
	gint64 start, end;
	gint64 rid;             /* its RECURRENCE-ID (original start) if the event repeats, else 0 */
	icalcomponent *comp;    /* its VEVENT, if the event repeats (master or override) */
	const char *summary, *location;
	gboolean allday;
} Occ;

extern GPtrArray *calendars;            /* Calendar*, in the sidebar's order */
extern gboolean store_loaded;

void store_init(void);
/* Read every calendar, a piece at a time (the window stays live); done when all are in. */
void store_load(void (*done)(gpointer), gpointer data);
void store_load_now(void);              /* all at once, for the daemon and the command line */
/* Read a folder again (after a sync, or a change by another program). */
void store_reload_dir(const char *dir);
/* Look at the calendar folders again: new, renamed and removed calendars. */
void store_rescan(void);
/* Watch the folders for changes by other programs (the daemon's syncs, Files);
 * changed is called (after a moment's quiet) once they're read again. */
void store_watch(void (*changed)(void));
/* Write any index that needs it (at exit). */
void store_flush(void);
Calendar *store_find_dir(const char *dir);
Calendar *store_find_id(const char *id);
Calendar *store_default_calendar(void);
/* Occurrences overlapping [from, to) in calendars shown (or all), sorted by start. */
GArray *store_range(gint64 from, gint64 to, gboolean all);
/* Does any shown event fall on each day? counts[i] for the day from + i days. */
void store_day_counts(gint64 from, int days, int *counts);
/* The calendar's own (not birthdays) a person can add to. */
gboolean calendar_writable(Calendar *c);
void calendar_free(Calendar *c);

Event *event_new(Calendar *c, gint64 start, gint64 end, gboolean allday, const char *summary);
/* A new event from a VCALENDAR (taken over), written to its own file in c. */
Event *event_from_root(Calendar *c, icalcomponent *root, GError **err);
icalcomponent *event_root(Event *e);    /* read the file if not read */
icalcomponent *event_master(Event *e);  /* the VEVENT without RECURRENCE-ID */
/* After changing e->root: write the file and update the event's quick fields. */
gboolean event_save(Event *e, GError **err);
gboolean event_delete(Event *e, GError **err);
gboolean event_move_to(Event *e, Calendar *to, GError **err);
Event *event_find_uid(const char *uid);
/* Undo: each change keeps what the file held before. Marks between undo_begin and
 * undo_end are undone together. */
void undo_begin(void);
void undo_end(void);
void undo_mark(Event *e);               /* call before changing (or deleting) e */
void undo_mark_new(const char *path);   /* a file about to be made */
gboolean undo_last(void);
gboolean undo_possible(void);
/* For the daemon: a fresh look at everything. */
void store_free_all(void);

/* Calendar colours, as Catalina's. */
extern const guint32 palette[7];
extern const char *const palette_names[7];
char *color_hex(guint32 c);
guint32 parse_color(const char *s, guint32 fallback);

/* ---- Repeats: recur.c ---- */

void event_occurrences(Event *e, gint64 from, gint64 to, GArray *out);
gint64 event_last_start(Event *e);
const char *event_rule_words(Event *e); /* "Every Week" etc., or NULL */

typedef enum { REPEAT_NONE, REPEAT_DAILY, REPEAT_WEEKLY, REPEAT_MONTHLY, REPEAT_YEARLY, REPEAT_CUSTOM } Repeat;
typedef enum { ENDS_NEVER, ENDS_COUNT, ENDS_UNTIL } RepeatEnd;
typedef struct {
	Repeat repeat;
	RepeatEnd ends;
	int count;
	gint64 until;           /* the last day it may happen on (a midnight) */
} RepeatRule;
void rule_get(icalcomponent *master, RepeatRule *r);
void rule_set(icalcomponent *master, const RepeatRule *r, gboolean allday);

typedef enum { SCOPE_ALL, SCOPE_ONE, SCOPE_FUTURE } Scope;
/* The VEVENT to change for this occurrence and scope: the master, an override (made
 * if need be) or a new series split from the old (made, and returned in *split). */
icalcomponent *occ_target(Occ *o, Scope s, Event **split);
/* Delete one occurrence, those from it on, or all. */
gboolean occ_delete(Occ *o, Scope s, GError **err);

/* ---- Birthdays: birthdays.c ---- */

Calendar *birthdays_calendar(void);
void birthdays_load(Calendar *c);
char *contacts_root(void);

/* ---- Alerts (VALARM) ---- */

/* The first alert's offset in minutes before the start (-1 none, -2 one we can't show). */
int event_alert(icalcomponent *ev);
void event_set_alert(icalcomponent *ev, int minutes, gboolean allday);
const char *alert_words(int minutes, gboolean allday);

/* ---- The window: window.c ---- */

extern GtkApplication *cal_app;
extern GtkWidget *main_window;
extern gint64 view_date;                /* the day the views are about */
extern Occ selected;                    /* the selected occurrence (ev NULL: none) */

void window_new(void);
void window_refresh(void);              /* redraw: something changed */
void window_go(gint64 day, ViewKind v); /* show this day, in this view */
void window_select(const Occ *o);
void window_status(const char *msg, gboolean error);
void window_sync(gboolean force);
void window_open_ics(GFile *f);         /* from Files: import it */
void window_new_event(void);
void window_reload_calendars(void);
void window_reload_all(void);           /* read everything again (the time zone changed) */
void window_show_event(const char *uid, gint64 when);
gboolean is_dark(void);
/* Colours for drawing, for light and dark. */
typedef struct {
	double bg[3], fg[3], dim[3], line[3], strong_line[3], weekend[3], today[3], gutter_text[3];
	double now[3];
} Palette;
const Palette *palette_now(void);
void color_rgb(guint32 c, double *r, double *g, double *b);

/* ---- Views: grid.c, month.c, year.c ---- */

extern gboolean want_editor;            /* open the popover on the selected event when it's next drawn */
/* Drawing helpers (grid.c). */
void round_rect(cairo_t *cr, double x, double y, double w, double h, double r);
typedef struct { double fill[3], bar[3], text[3], dim[3]; } EventInk;
void event_ink(guint32 color, gboolean sel, EventInk *ink);
PangoLayout *layout_text(GtkWidget *w, const char *text, double px, int weight);
void show_layout(cairo_t *cr, PangoLayout *l, double x, double y, const double rgb[3]);
/* The context menu for an event (Open, Delete, Calendar). */
void event_menu(GtkWidget *w, GdkEvent *e, const Occ *o, const GdkRectangle *at);

GtkWidget *grid_new(void);              /* Day and Week */
void grid_set(GtkWidget *g, gint64 first_day, int days);
void grid_scroll_to_hour(GtkWidget *g, double hour);
gboolean grid_now_visible(GtkWidget *g);
GtkWidget *month_new(void);
void month_set(GtkWidget *m, gint64 day);
GtkWidget *year_new(void);
void year_set(GtkWidget *y, int year);
GtkWidget *mini_new(void);              /* the sidebar's month */
void mini_set(GtkWidget *m, gint64 day);

/* ---- The event popover: editor.c ---- */

void editor_open(GtkWidget *relative, const GdkRectangle *at, Occ *o, gboolean is_new);
void editor_event_gone(Event *e);       /* the store is about to free e */
gboolean editor_is_open(void);
void editor_close(void);
/* Ask how much of a repeating event a change is for; -1 if cancelled. */
int ask_scope(GtkWindow *parent, gboolean deleting);
/* Delete an occurrence, asking about repeats; TRUE if deleted. */
gboolean delete_occ(GtkWindow *parent, Occ *o);
/* Move an occurrence by a number of seconds (start and end alike, or end only). */
void move_occ(GtkWindow *parent, Occ *o, gint64 new_start, gint64 new_end, gboolean allday);

/* ---- The settings window: prefs.c ---- */

void prefs_open(GtkWindow *parent, int page);

/* ---- Files: io.c ---- */

/* Read events from an .ics file into a calendar; how many, or -1 (err). */
int import_ics(const char *path, Calendar *into, GError **err);
gboolean export_ics(Calendar *c, const char *path, GError **err);
void import_dialog(GtkWindow *parent, const char *path);
void export_dialog(GtkWindow *parent, Calendar *c);

/* ---- Tests: selftest.c (g4-calendar --self-test) ---- */

int self_test(void);

/* ---- The daemon: daemon.c ---- */

int daemon_main(void);
gboolean daemon_running(void);
