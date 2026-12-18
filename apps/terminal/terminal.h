/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Terminal: G4 Linux's terminal, after the Mac's (Leopard and Snow Leopard).
 *
 * One process draws every window: the first g4-terminal becomes it, and each later
 * g4-terminal hands its command line, working directory and environment over D-Bus
 * and exits (as xfce4-terminal does), so a new window opens at once. */
#pragma once

#include <gtk/gtk.h>
#include <vte/vte.h>

#define TERM_APP_ID "org.g4linux.Terminal"
#define TERM_VERSION "1.0"

/* ---- Profiles: profiles.c ---- */

typedef struct {
	const char *name;
	GdkRGBA fg, bg, cursor, cursor_text, sel;
	GdkRGBA bold;           /* alpha 0: bold text in the text colour */
	GdkRGBA palette[16];
	double opacity;         /* the background's, where the screen is composited */
	gboolean dark;
} Profile;

void profiles_init(void);
int profile_count(void);
const Profile *profile_nth(int i);
const Profile *profile_find(const char *name);   /* NULL if there's none by that name */
const Profile *profile_default(void);
char *profiles_css(void);

typedef struct {
	char *profile;          /* new windows' profile */
	char *font;             /* the family: JetBrains Mono */
	int font_size;          /* points */
} Settings;

extern Settings settings;
void settings_load(void);
void settings_save(void);

/* ---- The command line: args.c ---- */

/* A window or a tab to open. */
typedef struct {
	gboolean tab;           /* --tab: in this request's window, or the newest one */
	char **argv;            /* -x / -e; NULL for a login shell */
	char *title, *role, *workdir, *profile, *font;
	int cols, rows, x, y;
	gboolean has_pos, hold, maximize, fullscreen, minimize;
	double zoom;
} Spec;

typedef struct {
	GPtrArray *specs;       /* Spec * */
	gboolean prefs;         /* --preferences */
	gboolean non_unique;    /* --disable-server */
	gboolean help, version;
} Request;

Request *request_parse(char **argv, GError **error);
void request_free(Request *r);
void print_usage(void);

/* ---- Windows and tabs: window.c ---- */

extern GtkApplication *term_app;
extern gint64 term_started;     /* when this process started (G4_TERMINAL_TIMING=1 shows the time to the first window) */

void term_startup(void);
void term_open(Request *r, const char *cwd, char **env);
gboolean term_has_windows(void);
void term_new_window(const char *cwd, char **env);
void term_settings_changed(const char *old_profile, int old_size);

/* ---- Preferences: prefs.c ---- */

void prefs_show(GtkWindow *parent);
