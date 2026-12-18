/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-lock: G4 Linux's lock screen and screen saver.
 *
 * Three programs, so that nothing the screen shows can unlock it by going wrong:
 *
 *   g4-lock         the locker. It watches for the Mac being left alone (dims, then
 *                   turns the screen off, then locks), and while locked it holds the
 *                   keyboard and pointer, covers every screen, reads the keys, keeps
 *                   the password, and draws a plain screen of its own. Small, and
 *                   only Xlib: it is the part that must not fail.
 *   g4-lock-ui      the lock screen people see (the blurred wallpaper, the clock,
 *                   their picture and name, the password field). A child of the
 *                   locker, drawn in a window inside its cover, which the locker
 *                   shows and hides; it never sees the password, only how many
 *                   letters are in it. If it stops or stops answering, the locker's
 *                   own screen shows and it is started again.
 *   g4-lock-auth    checks one password with PAM (service "g4-lock") and exits. A new
 *                   one for each try; the password reaches it through a pipe.
 *   savers          the screen savers: programs of their own in
 *                   /usr/libexec/g4linux/savers, each drawing into a window the
 *                   locker makes inside its cover (SAVERS.md). Run at the lowest
 *                   priority, stopped the moment someone is back, and killed if they
 *                   misbehave: the screen goes black, and the lock is untouched.
 *
 * If the locker itself stops while the screen is locked, its cover stays up (the X
 * server keeps it: RetainPermanent) and g4-session starts it again at once; it finds
 * its note that the screen is locked and locks again before anything else.
 */
#pragma once

#include <X11/Xlib.h>
#include <poll.h>
#include <stdbool.h>
#include <sys/types.h>

#define LOCK_VERSION "1"

#ifndef LIBEXEC
#define LIBEXEC "/usr/libexec/g4-lock"
#endif

#define PW_MAX 256              /* bytes of password kept; more are ignored */
#define MAX_SCREENS 8

/* The locker's state, on the root window, for the menu bar and `g4-lock --now`:
 * "unlocked", "saver" (the screen saver, no password needed yet), "locking" (taking
 * the keyboard: menus should close) or "locked". */
#define STATE_ATOM "_G4_LOCK_STATE"

/* ---- Settings: settings.c ---- */

typedef struct {
	int display_sleep;      /* seconds without use before the screen dims, then turns off; 0: never */
	int screen_saver;       /* seconds before the screen saver (the drifting wallpaper); 0: none */
	int require_password;   /* seconds after the screen saver begins or the screen turns off; -1: never */
	bool lock_on_lid;       /* lock when the lid closes */
	char saver[32];         /* the screen saver's name ("blank": none) */
	bool saver_on_battery;  /* run it on battery too (otherwise blank, to save power) */
} Settings;

extern Settings settings;
void settings_load(void);
bool settings_changed(void);            /* re-read it if the file changed; true if it did */
const char *settings_file(void);

/* ---- The locker: locker.c ---- */

enum { VIEW_PASSWORD, VIEW_SAVER };

extern Display *dpy;
extern bool locked;             /* the password is needed */
extern bool shown;              /* the cover is up, or about to be (locked, or the screen saver) */
extern double last_input;       /* when a key or the pointer last moved, while the cover is up */

double now(void);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool lock_init(bool session);   /* false: another locker has this display */
bool lock_now(bool relock);     /* lock (relock: after a crash: cover first, and never give up) */
void lock_restore_failures(int n);
void lock_request(double for_seconds);  /* lock, trying again for a while if a menu holds the keyboard */
bool saver_show(void);          /* the screen saver, without the password yet */
void saver_to_locked(void);     /* the screen saver has run long enough: the password is now needed */
void saver_hide(void);
void lock_wake(void);           /* someone is back: show the password field */
void lock_event(XEvent *e);
void lock_timers(double t, double *next);
void lock_child_exited(pid_t pid, int status);
int lock_poll_fds(struct pollfd *fds);  /* the children's pipes, to wait on; how many */
void lock_fds_ready(struct pollfd *fds, int n);
void set_state(const char *state);
void lock_cleanup_retained(void);
void lock_finish(void);         /* stopping (not locked): put things back */
Window lock_root(void);
void lock_watchdog(void);       /* the locker is held up: kill its helpers (signal-safe) */

/* ---- Screen savers: saver.c ---- */

#ifndef SAVERS
#define SAVERS "/usr/libexec/g4linux/savers"
#endif

void saver_start(Window cover, int w, int h);  /* the chosen saver, in a window inside the cover */
void saver_stop(void);                          /* freeze it at once, hide it, end it */
void saver_resize(int w, int h);
bool saver_child_exited(pid_t pid, int status); /* true if it was the saver */
void saver_timers(double t, double *next);
void saver_kill_now(void);                      /* from the watchdog (async-signal-safe) */
pid_t spawn(const char *prog, char *const argv[], int in, int out, bool lowly, char **env);

/* ---- The state on disk: state.c ---- */

void state_init(void);
bool state_locked_note(int *failures);  /* a note that this display is locked, by this X server */
void state_write(int failures);
void state_clear(void);

/* ---- Being left alone: idle.c ---- */

void idle_init(void);
void idle_timers(double t, double *next);
void idle_activity(void);       /* someone is back */
void idle_finish(void);
bool idle_event(XEvent *e);     /* an X server alarm of ours (XSync IDLETIME): handled */
int idle_fd(void);              /* the settings folder watched (inotify), to wait on; -1 if not */
void idle_fd_ready(void);
void display_off(void);
