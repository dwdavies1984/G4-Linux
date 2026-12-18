/* SPDX-License-Identifier: GPL-2.0-or-later */
/* apply.h: the settings X forgets at logout, read from their files and applied to
 * the screen: the keyboard (XKB), pointers and trackpads (XInput 2's libinput
 * properties), the screens' arrangement and the night tint (XRandR), and the alert
 * bell. Xlib and GLib only, so g4-settingsd, which applies them at each login and
 * keeps them applied, starts quickly; System Settings uses the same code.
 *
 * The files, in ~/.config/g4linux:
 *
 *   input     layout=nz-mac          the keyboard (g4-setup's names); unset: the system's
 *             repeat=yes             keys repeat when held
 *             repeat-delay=500       ms before they start
 *             repeat-rate=30         keys a second
 *             tap-to-click=yes       trackpads (an ADB one through pbbuttonsd)
 *             tracking-speed=0       -100 (slow) to 100 (fast): libinput's Accel Speed
 *             natural-scrolling=no   content moves with the fingers
 *
 *   displays  [Night Tint] mode=off|on|scheduled, warmth=0-100, from=21:00, to=07:00
 *             [Screens LVDS-1 VGA-1]  one group for each set of screens connected:
 *             LVDS-1=1024x768@60.00+0+0   each screen's size, refresh and place, or "off"
 *             primary=LVDS-1
 *
 *   sound     alert-volume=0-100     the alert bell (where the sound chip has no Beep control)
 *             output=CARD            the sound output wanted (an ALSA card's id)
 *             bluetooth=ADDRESS      of several Bluetooth outputs connected, the one chosen
 *             bluetooth-skip=ADDRESS...  connected, but the sound was moved away from them
 */
#pragma once

#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#include <glib.h>
#include "kv.h"

/* ---- The keyboard and pointers ---- */

/* Which settings the file has: only those are applied at login, so someone who never
 * changed them keeps what X and the system's xorg.conf.d give. */
enum { PREF_LAYOUT = 1, PREF_REPEAT = 2, PREF_TAP = 4, PREF_SPEED = 8, PREF_NATURAL = 16 };

typedef struct {
	unsigned set;           /* PREF_... */
	char layout[32];        /* g4-setup's name ("nz-mac") */
	gboolean repeat;
	int repeat_delay;       /* ms */
	int repeat_rate;        /* keys a second */
	gboolean tap_to_click;
	int tracking_speed;     /* -100 to 100 */
	gboolean natural_scrolling;
} InputPrefs;

typedef struct {
	const char *name;       /* g4-setup's (and the input file's) name */
	const char *label;      /* what people read */
	const char *xkb_layout, *xkb_variant;
} KeyLayout;

extern const KeyLayout key_layouts[];
extern const int n_key_layouts;
const KeyLayout *key_layout_named(const char *name);

void input_prefs_load(InputPrefs *p);
gboolean input_prefs_save(const InputPrefs *p);    /* the settings in p->set */
/* What the keyboard and the first trackpad and pointer do now (not the layout). */
void input_current(Display *dpy, InputPrefs *p);
void apply_keyboard_repeat(Display *dpy, const InputPrefs *p);
gboolean apply_keyboard_layout(Display *dpy, const char *name);
char *current_xkb_layout(Display *dpy);     /* "nz", "gb(mac)": the rules' layout and variant */

/* What apply_pointers found and set. */
typedef struct {
	int touchpads;          /* devices with libinput's tapping */
	int pointers;           /* devices with libinput's acceleration */
	char touchpad_name[64];
	gboolean adb_trackpad;  /* a G4 laptop's ADB trackpad, whose tapping pbbuttonsd sets */
	gboolean adb_no_taps_typing; /* ...and pbbuttonsd ignores its taps while keys are typed */
} PointerReport;
void apply_pointers(Display *dpy, const InputPrefs *p, PointerReport *report);

/* ---- Sound: the alert bell, and the output ---- */

int alert_volume_load(void);                /* 0-100; -1 when unset */
void apply_bell(Display *dpy, int percent);

/* The output is ALSA's default card, which ~/.asoundrc names (by its id, from
 * /proc/asound/cardN/id). System Settings writes that file only if it's its own or
 * there is none; when the card chosen is unplugged, g4-settingsd takes the file away
 * (the Mac's own sound again) and puts it back when it returns. */
char *sound_output_wanted(void);            /* the sound file's output=, or NULL: the Mac's own */
char *sound_output_current(void);           /* the card ~/.asoundrc names, if it's ours */
gboolean sound_asoundrc_ours(void);         /* there's none, or System Settings wrote it */
gboolean sound_card_present(const char *id);
gboolean sound_output_write(const char *id);  /* NULL: take ours away */
void sound_output_follow(void);             /* make ~/.asoundrc what's wanted and present */

/* Bluetooth headphones and speakers (bluez-alsa, over D-Bus): as on the Mac, the sound
 * goes to one as it connects, and comes back when it disconnects. ~/.asoundrc then
 * sends ALSA's default to it (bluealsa's PCM and mixer, behind plug for any format);
 * choosing another output in Sound while it's connected leaves it be until it
 * reconnects (bluetooth-skip=). */
typedef struct {
	char *address;          /* AA:BB:CC:DD:EE:FF */
	char *name;             /* what BlueZ calls it (its alias) */
	const char *profile;    /* "a2dp", or "sco" for a headset that has only that */
	guint32 sequence;       /* bluealsa's: higher connected later */
	guint32 sampling;       /* the link's rate (Hz), as the codec was set up; 0: not known */
	guint8 channels;
} BtOutput;
GPtrArray *sound_bt_outputs(void);          /* those connected now (BtOutput), latest first */
char *sound_bt_current(void);               /* the one ~/.asoundrc sends sound to, if it's ours */
gboolean sound_bt_write(const BtOutput *o);  /* (only if it would change: a rate too) */
void sound_bt_choose(const char *address);  /* Sound's choice: this one; NULL: a card instead */

/* ---- Screens ---- */

typedef struct {
	char name[32];          /* XRandR's: LVDS-1, VGA-1 */
	gboolean on;
	int w, h;               /* the mode's size */
	double rate;            /* Hz */
	int x, y;
	gboolean primary;
} ScreenPlace;

typedef struct {
	ScreenPlace s[8];
	int n;
} ScreenLayout;             /* where each connected screen goes */

/* The built-in screen's output: LVDS, eDP or the like (G4_SETTINGS_BUILTIN for tests). */
gboolean output_is_builtin(const char *name);
/* "LVDS-1 VGA-1": the connected outputs, sorted (the key for the displays file). */
char *connected_key(Display *dpy, XRRScreenResources *res);
/* As they are now. */
void layout_current(Display *dpy, XRRScreenResources *res, ScreenLayout *out);
/* Put the screens so: FALSE (and *error) if X refused. */
gboolean layout_apply(Display *dpy, const ScreenLayout *l, char **error);
/* The saved arrangement for the screens connected now, if there is one. */
gboolean layout_saved(Display *dpy, XRRScreenResources *res, ScreenLayout *out);
void layout_save(Display *dpy, XRRScreenResources *res, const ScreenLayout *l);
/* A mode of this output with that size and the nearest refresh (None: no such size). */
RRMode find_mode(XRRScreenResources *res, XRROutputInfo *o, int w, int h, double rate);
double mode_rate(const XRRModeInfo *m);
const XRRModeInfo *mode_info(XRRScreenResources *res, RRMode id);

/* ---- The night tint ---- */

typedef struct {
	int mode;               /* 0 off, 1 on, 2 between from and to */
	int warmth;             /* 0-100 */
	int from, to;           /* minutes after midnight */
} NightTint;

void night_tint_load(NightTint *t);
gboolean night_tint_save(const NightTint *t);
gboolean night_tint_wanted(const NightTint *t);  /* on now? */
void apply_night_tint(Display *dpy, gboolean on, int warmth);

/* ~/.config/g4linux/NAME */
char *g4_config_file(const char *name);
/* A system path (with G4_SETTINGS_ROOT before it, for the tests: only ever read). */
char *g4_system_path(const char *path);
