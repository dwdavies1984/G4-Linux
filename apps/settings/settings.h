/* SPDX-License-Identifier: GPL-2.0-or-later */
/* System Settings (g4-settings): G4 Linux's settings, in one window.
 *
 * After Mac OS X 10.15's settings window: Show All's grid of panes, each opened in place,
 * with back and forward, and search. Each pane reads and writes the settings files the
 * desktop already uses:
 *
 *   General             ~/.config/g4linux/appearance: Light, Dark, Auto, the accent (g4-settingsd)
 *   Desktop & Dock      ~/.config/g4linux/{wallpaper,dock-size,dock-style,effects}  (g4-shell, g4-compositor)
 *   Displays            the screens through XRandR; ~/.config/g4linux/displays; the backlight
 *   Sound               ALSA's mixer; ~/.asoundrc for the output; ~/.config/g4linux/sound
 *   Keyboard & Trackpad XKB and XInput 2; ~/.config/g4linux/input
 *   Energy Saver        /etc/g4linux/energy (pkexec g4-power --set); ~/.config/g4linux/lock
 *   Lock Screen         ~/.config/g4linux/lock (g4-lock), the savers in /usr/libexec/g4linux/savers
 *   Users & Login       ~/.face, the account's name and password, /etc/g4linux/login.conf
 *   Wi-Fi               the menu bar's own Wi-Fi window
 *   Bluetooth           BlueZ over D-Bus (pairing through btagent.h); ~/.config/g4linux/menubar
 *   Date & Time         the time zone, network time (chronyd), ~/.config/g4linux/clock
 *   Software Update     g4-update: up to date or not, Update Now; AUTO_UPDATE= in /etc/g4linux/update.conf
 *   Printers & Scanners CUPS's printers, and those nearby; ~/.cups/lpoptions; /etc/papersize (a module of its
 *                       own, pane-printers.c, loaded when it's first opened: printers-module.c)
 *
 * What needs root goes through pkexec to one small helper, g4-settings-helper
 * (helper.c), whose polkit actions (org.g4linux.settings.policy) are one per task.
 * The choices X forgets at logout (keyboard, trackpad, screens, the night tint) are
 * applied again at login by g4-settingsd (settingsd.c, apply.c).
 *
 *   g4-settings [PANE]    open System Settings (at PANE: general, desktop, displays, sound,
 *                         keyboard, energy, lock, users, wifi, bluetooth, datetime, update, printers)
 *   g4-settings --apply   apply the session's settings once (g4-settingsd --once)
 */
#pragma once

#include <gtk/gtk.h>
#include "kv.h"

#define SETTINGS_APP_ID "org.g4linux.Settings"
#define SETTINGS_VERSION "1.0"

#ifndef HELPER
#define HELPER "/usr/libexec/g4-settings-helper"
#endif
#ifndef SETTINGSD
#define SETTINGSD "/usr/libexec/g4-settingsd"
#endif
#ifndef SAVERS
#define SAVERS "/usr/libexec/g4linux/savers"
#endif
#define DATA "/usr/share/g4linux"

/* ---- The window and its panes: main.c ---- */

typedef struct Pane Pane;
struct Pane {
	const char *id;                 /* g4-settings ID */
	const char *title;
	const char *icon;               /* a symbolic icon, drawn white on its colour */
	double r, g, b;                 /* the colour of its square in the sidebar */
	const char *keywords;           /* more words the search field finds it by */
	gboolean section;               /* in Show All's band of the computer's settings (else the personal ones) */
	GtkWidget *(*build)(void);      /* its contents, made the first time it's shown */
	void (*shown)(void);            /* each time it's shown: read the settings again */
	void (*hidden)(void);           /* another pane is shown: stop previews and timers */
	void (*activated)(void);        /* chosen (clicked, or named on the command line) */
	GtkWidget *page;
};

extern GtkWidget *settings_window;
void settings_show_pane(const char *id);
void settings_fit(void);        /* the window to the pane's new height (rows shown or hidden) */
void settings_lock_refresh(void);   /* the footer's lock again (after a change through the helper) */

/* ---- Each pane: pane-*.c ---- */

GtkWidget *general_build(void);
void general_shown(void);
GtkWidget *desktop_build(void);
void desktop_shown(void);
GtkWidget *displays_build(void);
void displays_shown(void);
void displays_hidden(void);
GtkWidget *sound_build(void);
void sound_shown(void);
void sound_hidden(void);
GtkWidget *input_build(void);
void input_shown(void);
GtkWidget *energy_build(void);
void energy_shown(void);
void energy_hidden(void);
GtkWidget *lock_build(void);
void lock_shown(void);
void lock_hidden(void);
GtkWidget *users_build(void);
void users_shown(void);
/* The account, for Show All's top band (pane-users.c). */
void account_face_draw(GtkWidget *w, cairo_t *cr, double r);
const char *account_name(void);
void account_refresh(void);
GtkWidget *wifi_build(void);
void wifi_shown(void);
void wifi_activated(void);
GtkWidget *bluetooth_build(void);
void bluetooth_shown(void);
void bluetooth_hidden(void);
GtkWidget *datetime_build(void);
void datetime_shown(void);
void datetime_hidden(void);
GtkWidget *update_build(void);
void update_shown(void);
GtkWidget *printers_build(void);
void printers_shown(void);
void printers_hidden(void);

/* g4-lock's settings, ~/.config/g4linux/lock (pane-lock.c): shared by Energy Saver. */
KvFile *lock_file(void);
/* A time in it: "10", "30s", "5m", "1h" as g4-lock reads them (unit: what a bare number
 * counts, 1 or 60), in seconds; -1 for never. */
int lock_seconds(KvFile *kv, const char *key, int unit, int fallback);
/* "Require password: immediately / after 5 seconds / ... / never", kept in step. */
GtkWidget *password_combo_new(void);
void password_combo_fill(GtkWidget *combo);

/* ---- Laying out a pane: ui.c ----
 * A pane is a column of groups, as the Mac's: a heading, then a white rounded box of
 * rows, each a label on the left and its control on the right. */

GtkWidget *page_new(void);                                  /* the pane's column */
GtkWidget *group_new(GtkWidget *page, const char *heading); /* a group; NULL: no heading */
GtkWidget *group_row(GtkWidget *group, const char *label, GtkWidget *control);
GtkWidget *group_add(GtkWidget *group, GtkWidget *child);   /* a row of anything */
void row_set_visible(GtkWidget *row, gboolean on);          /* a row, with the line above it */
GtkWidget *note_new(const char *text);                      /* small grey words */
GtkWidget *row_note(GtkWidget *page, const char *text);    /* small grey words below a group */
GtkWidget *page_finish(GtkWidget *page);                    /* headed groups as tabs (main.c, once built) */
GtkWidget *switch_new(gboolean on, GCallback toggled, gpointer data);
/* A slider with words at either end ("Slow" ... "Fast"). */
GtkWidget *slider_new(double min, double max, double step, const char *lo, const char *hi, GtkWidget **scale);
GtkWidget *combo_new(const char *const *labels, int active, GCallback changed, gpointer data);
void message(const char *title, const char *detail);        /* a sheet with OK */
gboolean confirm(const char *title, const char *detail, const char *yes);
void ui_init_css(void);
void block_signals(GtkWidget *w, gpointer func, gboolean block);

/* ---- Files and programs: util.c ---- */

/* ~/.config/g4linux/NAME (XDG_CONFIG_HOME's, as g4-shell finds it). */
char *config_path(const char *name);
/* A path of the system's: with G4_SETTINGS_ROOT before it when that is set, so the
 * tests can give the panes a pretend system (never used for writing as root). */
char *sys_path(const char *path);
gboolean live_cd(void);
gboolean in_group(const char *group);

/* Start a program (argv, never a shell), and forget it. */
void spawn(const char *const *argv);
/* Is a program of this account's running? (as pgrep -u ME -x NAME) */
GPtrArray *my_processes(const char *name);  /* pids, as GINT_TO_POINTER */
void signal_mine(const char *name, int sig);

/* The helper, through pkexec: argv after the helper's own name. done(ok, error, data)
 * once it has finished; error is NULL when it was cancelled at the password prompt. */
typedef void (*HelperDone)(gboolean ok, const char *error, gpointer data);
void run_helper(const char *const *args, GBytes *input, HelperDone done, gpointer data);
/* Any program, as run_helper: pkexec /usr/bin/g4-power --set ... */
void run_privileged(const char *const *argv, GBytes *input, HelperDone done, gpointer data);

/* The menu bar (g4-shell), as `g4-shell --open WHAT` and `g4-shell --wallpaper FILE`
 * ask it: a property on the root window it watches. */
void shell_open(const char *what);
void shell_wallpaper(const char *file);

/* The account's password, through passwd(1) in a pseudo-terminal (passwd.c). */
typedef void (*PasswdDone)(gboolean ok, const char *error, gpointer data);
void passwd_change(const char *old_pw, const char *new_pw, PasswdDone done, gpointer data);

/* Seconds as a person says them: "5 minutes", "1 hour", "30 seconds". */
char *say_duration(int seconds);
