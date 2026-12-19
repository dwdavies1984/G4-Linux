/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-settingsd: System Settings' choices that X forgets at logout, applied at each
 * login and kept applied while the session lasts (g4-session starts it):
 *
 *   - the keyboard's layout and key repeat, and the trackpad's and mouse's settings,
 *     again for each keyboard or pointer plugged in later (X gives a new one X's own);
 *   - the screens as they were last arranged for the screens connected; a screen
 *     plugged in that has no arrangement yet goes to the right of the others, and one
 *     unplugged is turned off, with the desktop made the size of those left;
 *   - the night tint, on and off at the hours chosen;
 *   - the alert bell's volume; and the sound output, back to the Mac's own while the
 *     card chosen is unplugged, and to Bluetooth headphones or speakers while they're
 *     connected (bluez-alsa's PCMs, watched on the system bus);
 *   - the look: it is the session's XSETTINGS manager, so every GTK program takes its
 *     theme, icons, fonts and pointer from here, and follows a change at once: Light,
 *     Dark or Auto (dark from sunset to sunrise) and the accent colour (appearance.h)
 *     become a theme made for them, and the rest comes from settings.ini.
 *
 * Xlib and GLib (with its D-Bus, for Bluetooth sound) only, and asleep in poll() between
 * changes: GLib's main context is polled with the rest.
 *
 *   g4-settingsd          apply, then keep watching (the session's)
 *   g4-settingsd --once   apply and exit (g4-settings --apply)
 */
#define _GNU_SOURCE
#include "apply.h"
#include "appearance.h"

#include <X11/extensions/XInput2.h>
#include <X11/Xatom.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <time.h>
#include <unistd.h>

static Display *dpy;
static char *last_screens;          /* the connected outputs we last arranged for */
static int tint_applied = -1;       /* the night tint we last set: 0 off, 1 on */
static int tint_warmth = -1;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("g4-settingsd: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

static double now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

/* ---- The keyboard and pointers ---- */

static void apply_input(gboolean layout_too)
{
	InputPrefs p;
	input_prefs_load(&p);
	if ((p.set & PREF_LAYOUT) && layout_too) {
		/* Only if it isn't so already: making a keymap costs the X server a moment. */
		const KeyLayout *k = key_layout_named(p.layout);
		g_autofree char *now = current_xkb_layout(dpy);
		g_autofree char *want = k->xkb_variant ? g_strdup_printf("%s(%s)", k->xkb_layout, k->xkb_variant) : g_strdup(k->xkb_layout);
		if (g_strcmp0(now, want) && !apply_keyboard_layout(dpy, p.layout))
			say("couldn't set the keyboard layout %s", p.layout);
	}
	if (p.set & PREF_REPEAT)
		apply_keyboard_repeat(dpy, &p);
	PointerReport r;
	apply_pointers(dpy, &p, &r);
	XFlush(dpy);
}

/* ---- Screens ---- */

static gboolean same_layout(const ScreenLayout *a, const ScreenLayout *b)
{
	if (a->n != b->n)
		return FALSE;
	for (int i = 0; i < a->n; i++) {
		const ScreenPlace *s = &a->s[i], *t = NULL;
		for (int k = 0; k < b->n && !t; k++)
			if (!strcmp(b->s[k].name, s->name))
				t = &b->s[k];
		if (!t || s->on != t->on || (s->on && (s->w != t->w || s->h != t->h || s->x != t->x || s->y != t->y ||
						       (s->rate > 0 && t->rate > 0 && (s->rate - t->rate > .05 || t->rate - s->rate > .05)))))
			return FALSE;
	}
	return TRUE;
}

static void apply_tint(gboolean force);

static void screens_changed(gboolean at_login)
{
	/* Asking each connector (a probe), not X's last answer: a VGA port with no hot-plug
	 * detection (as on some G4s) only says a screen came or went when asked. Only at
	 * login and after RandR says something changed, so it costs nothing at rest. */
	XRRScreenResources *res = XRRGetScreenResources(dpy, DefaultRootWindow(dpy));
	if (!res)
		return;
	g_autofree char *key = connected_key(dpy, res);
	if (!at_login && !g_strcmp0(key, last_screens)) {
		/* Not a screen plugged in or out: our own change, or System Settings'. */
		XRRFreeScreenResources(res);
		apply_tint(TRUE);
		return;
	}
	ScreenLayout want, now;
	layout_current(dpy, res, &now);
	gboolean have = layout_saved(dpy, res, &want);
	if (!have && !at_login) {
		/* A screen with no arrangement yet: on, at its best size, right of the others;
		 * and none left on that has gone (layout_apply turns off what isn't listed). */
		want = now;
		int right = 0;
		for (int i = 0; i < want.n; i++)
			if (want.s[i].on)
				right = MAX(right, want.s[i].x + want.s[i].w);
		for (int i = 0; i < want.n; i++) {
			ScreenPlace *s = &want.s[i];
			if (s->on)
				continue;
			for (int k = 0; k < res->noutput; k++) {
				XRROutputInfo *o = XRRGetOutputInfo(dpy, res, res->outputs[k]);
				if (o && !strcmp(o->name, s->name) && o->nmode) {
					const XRRModeInfo *m = mode_info(res, o->modes[0]);   /* the preferred is first */
					if (m) {
						s->on = TRUE;
						s->w = (int)m->width;
						s->h = (int)m->height;
						s->rate = mode_rate(m);
						s->x = right;
						s->y = 0;
						right += s->w;
					}
				}
				if (o)
					XRRFreeOutputInfo(o);
			}
		}
		have = TRUE;
	}
	XRRFreeScreenResources(res);
	if (have && !same_layout(&want, &now)) {
		g_autofree char *error = NULL;
		if (!layout_apply(dpy, &want, &error))
			say("screens %s: %s", key, error ? error : "not arranged");
		else
			say("screens %s arranged", key);
	}
	g_free(last_screens);
	last_screens = g_steal_pointer(&key);
	apply_tint(TRUE);
}

/* ---- The night tint ---- */

static void apply_tint(gboolean force)
{
	NightTint t;
	night_tint_load(&t);
	int on = night_tint_wanted(&t);
	if (!force && on == tint_applied && (!on || t.warmth == tint_warmth))
		return;
	/* (Nothing to undo if it was never on: leave the screens' ramps alone.) */
	if (on || tint_applied == 1 || (force && tint_applied >= 0))
		apply_night_tint(dpy, on, t.warmth);
	tint_applied = on;
	tint_warmth = t.warmth;
	XFlush(dpy);
}

/* ---- Sound ---- */

static void apply_sound(void)
{
	int v = alert_volume_load();
	if (v >= 0)
		apply_bell(dpy, v);
	sound_output_follow();
	XFlush(dpy);
}


/* Bluetooth sound came or went (a PCM of bluealsa's, or bluealsa itself): the output
 * follows, once it has settled. */
static void on_bluealsa(GDBusConnection *bus, const char *sender, const char *path, const char *iface,
			const char *signal, GVariant *params, gpointer due)
{
	(void)bus; (void)sender; (void)path; (void)iface; (void)signal; (void)params;
	*(double *)due = now_ms() + 400;
}


/* ---- The look: XSETTINGS ---- */

/* The settings GTK programs read from the XSETTINGS manager: what settings.ini says
 * (the system's, then the person's), with the theme made for Appearance. */
typedef struct {
	const char *ini, *xname;
	gboolean is_int;
} IniMap;

static const IniMap INI_MAP[] = {
	{"gtk-icon-theme-name", "Net/IconThemeName", FALSE},
	{"gtk-font-name", "Gtk/FontName", FALSE},
	{"gtk-cursor-theme-name", "Gtk/CursorThemeName", FALSE},
	{"gtk-cursor-theme-size", "Gtk/CursorThemeSize", TRUE},
	{"gtk-enable-animations", "Gtk/EnableAnimations", TRUE},
	{"gtk-decoration-layout", "Gtk/DecorationLayout", FALSE},
	{"gtk-menu-images", "Gtk/MenuImages", TRUE},
	{"gtk-button-images", "Gtk/ButtonImages", TRUE},
	{"gtk-xft-antialias", "Xft/Antialias", TRUE},
	{"gtk-xft-hinting", "Xft/Hinting", TRUE},
	{"gtk-xft-hintstyle", "Xft/HintStyle", FALSE},
	{"gtk-xft-rgba", "Xft/RGBA", FALSE},
	{"gtk-xft-dpi", "Xft/DPI", TRUE},
};

typedef struct {
	char *name, *str;
	int num;
	gboolean is_int;
	guint32 changed;          /* the serial it last changed at */
} XSetting;

static GPtrArray *xsettings;    /* XSetting* */
static guint32 xs_serial;
static Window xs_window;
static Atom xs_selection, xs_atom;
static gboolean xs_owner;
static char *theme_css;          /* the Appearance theme's CSS now */
static int theme_slot;           /* 1 or 2: G4-Appearance-N (a new name makes GTK read it again) */
static time_t auto_next;         /* when Auto next changes (0: never) */

static void xs_free(gpointer p)
{
	XSetting *x = p;
	g_free(x->name);
	g_free(x->str);
	g_free(x);
}

static XSetting *xs_find(const char *name)
{
	for (guint i = 0; i < xsettings->len; i++) {
		XSetting *x = xsettings->pdata[i];
		if (!strcmp(x->name, name))
			return x;
	}
	return NULL;
}

/* Set one; TRUE if it changed. */
static gboolean xs_put(const char *name, const char *str, int num, gboolean is_int)
{
	XSetting *x = xs_find(name);
	if (x && x->is_int == is_int && (is_int ? x->num == num : !g_strcmp0(x->str, str)))
		return FALSE;
	if (!x) {
		x = g_new0(XSetting, 1);
		x->name = g_strdup(name);
		g_ptr_array_add(xsettings, x);
	}
	g_free(x->str);
	x->str = is_int ? NULL : g_strdup(str ? str : "");
	x->num = num;
	x->is_int = is_int;
	x->changed = xs_serial + 1;
	return TRUE;
}

static void pad4(GByteArray *b)
{
	static const guint8 zero[4] = {0};
	if (b->len % 4)
		g_byte_array_append(b, zero, 4 - b->len % 4);
}

static void put32(GByteArray *b, guint32 v)
{
	/* in this processor's own order, which the header says (big-endian on a G4) */
	g_byte_array_append(b, (const guint8 *)&v, 4);
}

static void put16(GByteArray *b, guint16 v)
{
	g_byte_array_append(b, (const guint8 *)&v, 2);
}

/* The settings as the XSETTINGS property: byte order, serial, count, then each one. */
static void xs_publish(void)
{
	if (!xs_owner)
		return;
	xs_serial++;
	GByteArray *b = g_byte_array_new();
	guint8 head[4] = {G_BYTE_ORDER == G_BIG_ENDIAN ? MSBFirst : LSBFirst, 0, 0, 0};
	g_byte_array_append(b, head, 4);
	put32(b, xs_serial);
	put32(b, xsettings->len);
	for (guint i = 0; i < xsettings->len; i++) {
		XSetting *x = xsettings->pdata[i];
		guint8 t[2] = {x->is_int ? 0 : 1, 0};
		g_byte_array_append(b, t, 2);
		put16(b, (guint16)strlen(x->name));
		g_byte_array_append(b, (const guint8 *)x->name, strlen(x->name));
		pad4(b);
		put32(b, x->changed);
		if (x->is_int) {
			put32(b, (guint32)x->num);
		} else {
			put32(b, strlen(x->str));
			g_byte_array_append(b, (const guint8 *)x->str, strlen(x->str));
			pad4(b);
		}
	}
	XChangeProperty(dpy, xs_window, xs_atom, xs_atom, 8, PropModeReplace, b->data, (int)b->len);
	XFlush(dpy);
	g_byte_array_unref(b);
}

/* Become the screen's XSETTINGS manager (ICCCM's manager selection, as the XSETTINGS
 * specification says), and say so to anyone waiting for one. */
static gboolean xs_take(void)
{
	Window root = DefaultRootWindow(dpy);
	char sel[32];
	g_snprintf(sel, sizeof sel, "_XSETTINGS_S%d", DefaultScreen(dpy));
	xs_selection = XInternAtom(dpy, sel, False);
	xs_atom = XInternAtom(dpy, "_XSETTINGS_SETTINGS", False);
	Window was = XGetSelectionOwner(dpy, xs_selection);
	if (was != None)
		say("another XSETTINGS manager (window 0x%lx) is replaced", was);
	xs_window = XCreateSimpleWindow(dpy, root, -10, -10, 1, 1, 0, 0, 0);
	XSelectInput(dpy, xs_window, PropertyChangeMask | StructureNotifyMask);
	/* a real timestamp, as ICCCM wants: from a property change of our own */
	unsigned char nothing = 0;
	XChangeProperty(dpy, xs_window, XA_WM_NAME, XA_STRING, 8, PropModeAppend, &nothing, 0);
	XEvent ev;
	XWindowEvent(dpy, xs_window, PropertyChangeMask, &ev);
	Time t = ev.xproperty.time;
	XSetSelectionOwner(dpy, xs_selection, xs_window, t);
	if (XGetSelectionOwner(dpy, xs_selection) != xs_window) {
		say("couldn't become the XSETTINGS manager");
		return FALSE;
	}
	xs_owner = TRUE;
	XClientMessageEvent m = {0};
	m.type = ClientMessage;
	m.window = root;
	m.message_type = XInternAtom(dpy, "MANAGER", False);
	m.format = 32;
	m.data.l[0] = (long)t;
	m.data.l[1] = (long)xs_selection;
	m.data.l[2] = (long)xs_window;
	XSendEvent(dpy, root, False, StructureNotifyMask, (XEvent *)&m);
	XFlush(dpy);
	return TRUE;
}

/* libg4-appearance (appearance-module.c) installed? (or, for the tests, in $GTK_PATH/modules) With it, a switch
 * keeps the theme's name and says the new colours in Gtk/ColorScheme: no program reads its theme again. */
static gboolean have_module(void)
{
	static int have = -1;
	if (have < 0) {
		g_autofree char *p = g4_system_path(GTK_MODULE);
		have = g_file_test(p, G_FILE_TEST_EXISTS);
		const char *gp = g_getenv("GTK_PATH");
		if (!have && gp) {
			g_autofree char *q = g_build_filename(gp, "modules", "libg4-appearance.so", NULL);
			have = g_file_test(q, G_FILE_TEST_EXISTS);
		}
	}
	return have;
}

/* Write the Appearance theme (only when it changed): in the slot not in use, a new name, so that GTK reads it
 * again; or, IN_PLACE (with libg4-appearance), in the same one, for programs started from now on. */
static const char *appearance_theme(const Appearance *a, gboolean dark, gboolean in_place)
{
	static char name[32];
	g_autofree char *dir = g4_theme_dir();
	if (!dir)
		return "G4";
	g_autofree char *css = appearance_css(a, dark, dir);
	if (theme_css && !strcmp(css, theme_css) && theme_slot) {
		g_snprintf(name, sizeof name, "G4-Appearance-%d", theme_slot);
		/* (still there? Someone may have cleared ~/.local/share/themes: if not, written again) */
		g_autofree char *have = g_build_filename(g_get_user_data_dir(), "themes", name, "gtk-3.0", "gtk.css", NULL);
		if (g_file_test(have, G_FILE_TEST_EXISTS))
			return name;
	}
	int slot = in_place && theme_slot ? theme_slot : theme_slot == 1 ? 2 : 1;
	g_autofree char *tdir = g_build_filename(g_get_user_data_dir(), "themes", NULL);
	g_snprintf(name, sizeof name, "G4-Appearance-%d", slot);
	g_autofree char *gdir = g_build_filename(tdir, name, "gtk-3.0", NULL);
	g_mkdir_with_parents(gdir, 0755);
	g_autofree char *f = g_build_filename(gdir, "gtk.css", NULL);
	g_autofree char *fd = g_build_filename(gdir, "gtk-dark.css", NULL);
	/* (a program that asks for dark gets dark, with the same accent) */
	g_autofree char *css_dark = appearance_css(a, TRUE, dir);
	g_autofree char *index = g_build_filename(tdir, name, "index.theme", NULL);
	g_autofree char *idx = g_strdup_printf("[Desktop Entry]\nType=X-GNOME-Metatheme\nName=%s\n"
					       "Comment=G4, as System Settings' General pane has it (made by g4-settingsd)\n"
					       "\n[X-GNOME-Metatheme]\nGtkTheme=%s\n", name, name);
	if (!g_file_set_contents(f, css, -1, NULL) || !g_file_set_contents(fd, css_dark, -1, NULL)) {
		say("couldn't write the theme in %s", gdir);
		return "G4";
	}
	g_file_set_contents(index, idx, -1, NULL);
	g_free(theme_css);
	theme_css = g_steal_pointer(&css);
	theme_slot = slot;
	return name;
}

/* Everything GTK programs take from here, from the files; published if any changed. */
static void apply_look(void)
{
	double t0 = now_ms();
	if (!xsettings)
		xsettings = g_ptr_array_new_with_free_func(xs_free);
	GKeyFile *k = g_key_file_new();
	g_autofree char *sys = g4_system_path("/etc/gtk-3.0/settings.ini");
	g_autofree char *user = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "settings.ini", NULL);
	const char *files[] = {sys, user};
	gboolean changed = FALSE;
	g_autofree char *theme = NULL, *modules = NULL, *icons = NULL;
	for (int f = 0; f < 2; f++) {
		g_key_file_free(k);
		k = g_key_file_new();
		if (!g_key_file_load_from_file(k, files[f], G_KEY_FILE_NONE, NULL))
			continue;
		for (gsize i = 0; i < G_N_ELEMENTS(INI_MAP); i++) {
			GError *e = NULL;
			if (INI_MAP[i].is_int) {
				/* (true/false or numbers) */
				g_autofree char *v = g_key_file_get_value(k, "Settings", INI_MAP[i].ini, &e);
				if (!e && v) {
					g_strstrip(v);
					int n = !g_ascii_strcasecmp(v, "true") ? 1 : !g_ascii_strcasecmp(v, "false") ? 0 : atoi(v);
					changed |= xs_put(INI_MAP[i].xname, NULL, n, TRUE);
				}
			} else {
				g_autofree char *v = g_key_file_get_string(k, "Settings", INI_MAP[i].ini, &e);
				if (!e && v && !strcmp(INI_MAP[i].ini, "gtk-icon-theme-name")) {
					g_free(icons);   /* (published below, once Light or Dark is known) */
					icons = g_strdup(g_strstrip(v));
				} else if (!e && v)
					changed |= xs_put(INI_MAP[i].xname, g_strstrip(v), 0, FALSE);
			}
			g_clear_error(&e);
		}
		g_autofree char *tn = g_key_file_get_string(k, "Settings", "gtk-theme-name", NULL);
		if (tn) {
			g_free(theme);
			theme = g_strdup(g_strstrip(tn));
		}
		g_autofree char *mo = g_key_file_get_string(k, "Settings", "gtk-modules", NULL);
		if (mo) {
			g_free(modules);
			modules = g_strdup(g_strstrip(mo));
		}
	}
	g_key_file_free(k);
	/* Appearance is for G4's theme: someone who chose another keeps theirs. */
	Appearance a;
	appearance_load(&a);
	time_t now = time(NULL);
	gboolean appear_dark = appearance_is_dark(&a, now);
	auto_next = appearance_next_change(&a, now);
	gboolean g4 = !theme || !g_ascii_strcasecmp(theme, "G4"), fast = have_module();
	const char *name = g4 ? appearance_theme(&a, appear_dark, fast) : theme;
	changed |= xs_put("Net/ThemeName", name, 0, FALSE);
	/* G4's icons in Dark are G4-Dark's: WhiteSur's small action and place icons (toolbars,
	 * buttons, lists), dark grey in G4, drawn light, so other programs' icons show on a
	 * dark window (our own programs' are symbolic: GTK colours those). GTK programs change
	 * over as they are, as for the theme. */
	if (icons) {
		g_autofree char *dark_index = g4_system_path("/usr/share/icons/G4-Dark/index.theme");
		gboolean g4_dark = g4 && appear_dark && !g_ascii_strcasecmp(icons, "G4") &&
				   g_file_test(dark_index, G_FILE_TEST_EXISTS);
		changed |= xs_put("Net/IconThemeName", g4_dark ? "G4-Dark" : icons, 0, FALSE);
	}
	/* The menu bar (g4-shell) shows the program in front's own menus, as the Mac's: GTK
	 * programs (GtkApplicationWindow) don't draw their own menu bar, nor their own menu
	 * (under their name), as well. */
	changed |= xs_put("Gtk/ShellShowsMenubar", NULL, 1, TRUE);
	changed |= xs_put("Gtk/ShellShowsAppMenu", NULL, 1, TRUE);
	if (fast) {
		/* every GTK 3 program loads libg4-appearance (and the person's own modules, after it), which lays
		 * these colours over the theme when they change */
		g_autofree char *dir = g4_theme_dir();
		g_autofree char *cs = g4 && dir ? appearance_colours_css(&a, appear_dark, dir) : g_strdup("");
		g_autofree char *mods = modules && *modules ? g_strconcat("g4-appearance:", modules, NULL)
							    : g_strdup("g4-appearance");
		changed |= xs_put("Gtk/ColorScheme", cs, 0, FALSE);
		changed |= xs_put("Gtk/Modules", mods, 0, FALSE);
	}
	/* For what isn't GTK (g4-wm's frames, g4-shell's menu bar and Dock, the compositor):
	 * the same choice on the root window, as "dark accent=#0a84ff", to watch for. */
	const AccentColor *ac = &accents[a.accent];
	g_autofree char *look = g_strdup_printf("%s accent=#%06x mode=%s", appear_dark ? "dark" : "light",
						appear_dark ? ac->dark : ac->light,
						a.mode == APPEAR_AUTO ? "auto" : appear_dark ? "dark" : "light");
	static char *last_look;
	if (g_strcmp0(look, last_look)) {   /* (only when it changes: those watching wake only then) */
		Atom look_atom = XInternAtom(dpy, "_G4_APPEARANCE", False), utf8 = XInternAtom(dpy, "UTF8_STRING", False);
		XChangeProperty(dpy, DefaultRootWindow(dpy), look_atom, utf8, 8, PropModeReplace, (const unsigned char *)look,
				(int)strlen(look));
		g_free(last_look);
		last_look = g_strdup(look);
	}
	if (changed) {
		xs_publish();
		say("look: %s (%s, accent %s)%s, %.0f ms", name, appear_dark ? "dark" : "light", accents[a.accent].id,
		    a.mode == APPEAR_AUTO ? ", automatic" : "", now_ms() - t0);
		if (auto_next) {
			struct tm lt;
			localtime_r(&auto_next, &lt);
			say("Auto: %s at %02d:%02d", appear_dark ? "light" : "dark", lt.tm_hour, lt.tm_min);
		}
	}
}

/* ---- Watching ---- */

static volatile sig_atomic_t stop;
static void on_term(int sig) { (void)sig; stop = 1; }

/* ---- The login window's wallpaper ---- */

/* The person's wallpaper as the login window shows it (blurred and dimmed, at a quarter of
 * the screen's size), made by g4-login --login-wallpaper and kept for the login window by
 * g4-settings-helper (it can't read home folders, where people's own pictures are). Made
 * again when the wallpaper or the screen's size changes: what it was made from is noted in
 * ~/.cache/g4linux/login-wallpaper. In the background (and reaped by GLib), as the person;
 * the note only once the helper has kept it. */
static void login_wallpaper(void)
{
	g_autofree char *setting = g4_config_file("wallpaper"), *path = NULL;
	g_autofree char *note = g_build_filename(g_get_user_cache_dir(), "g4linux", "login-wallpaper", NULL);
	g_autofree char *was = NULL;
	g_file_get_contents(note, &was, NULL, NULL);
	g_autofree char *key = NULL;
	const char *op = "login-wallpaper";
	GStatBuf st;
	if (g_file_get_contents(setting, &path, NULL, NULL) && *g_strstrip(path)) {
		if (g_stat(path, &st) || !S_ISREG(st.st_mode))
			return;         /* (gone: the one kept stays) */
		key = g_strdup_printf("1 %s %lld %lld %dx%d", path, (long long)st.st_size, (long long)st.st_mtime,
				      DisplayWidth(dpy, DefaultScreen(dpy)), DisplayHeight(dpy, DefaultScreen(dpy)));
	} else {
		if (!was || !strcmp(was, "none"))
			return;         /* (the system's: nothing of theirs kept) */
		key = g_strdup("none");
		op = "login-wallpaper-remove";
	}
	if (was && !strcmp(was, key))
		return;
	g_autofree char *dir = g_path_get_dirname(note);
	g_mkdir_with_parents(dir, 0700);
	const char *script = !strcmp(op, "login-wallpaper")
		? "g4-login --login-wallpaper \"$1\" | pkexec \"$2\" login-wallpaper && printf %s \"$3\" > \"$4\""
		: "pkexec \"$2\" login-wallpaper-remove && printf %s \"$3\" > \"$4\"";
	char *argv[] = {"sh", "-c", (char *)script, "sh", path ? path : "", HELPER, key, note, NULL};
	g_autoptr(GError) e = NULL;
	if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, &e))
		say("can't keep the wallpaper for the login window: %s", e->message);
}

int main(int argc, char **argv)
{
	gboolean once = argc > 1 && !strcmp(argv[1], "--once");
	if (argc > 1 && !once) {
		fprintf(stderr, "usage: g4-settingsd [--once]\n");
		return 2;
	}
	dpy = XOpenDisplay(NULL);
	if (!dpy) {
		say("can't open the display");
		return 1;
	}
	Window root = DefaultRootWindow(dpy);
	apply_input(TRUE);
	apply_sound();
	int rr_event = 0, rr_error = 0;
	gboolean rr = XRRQueryExtension(dpy, &rr_event, &rr_error);
	if (rr)
		screens_changed(TRUE);
	else
		apply_tint(FALSE);
	XSync(dpy, False);
	if (once)
		return 0;
	/* (not with --once: the manager is whoever is still running) */
	xsettings = g_ptr_array_new_with_free_func(xs_free);
	if (xs_take())
		apply_look();

	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);
	signal(SIGHUP, on_term);
	/* Keyboards and pointers coming and going (XInput 2), and screens (RandR). */
	int xi_opcode = 0, ev, err, major = 2, minor = 4;
	if (XQueryExtension(dpy, "XInputExtension", &xi_opcode, &ev, &err) && XIQueryVersion(dpy, &major, &minor) == Success) {
		unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {0};
		XISetMask(bits, XI_HierarchyChanged);
		XIEventMask m = {.deviceid = XIAllDevices, .mask_len = sizeof bits, .mask = bits};
		XISelectEvents(dpy, root, &m, 1);
	}
	if (rr)
		XRRSelectInput(dpy, root, RRScreenChangeNotifyMask | RROutputChangeNotifyMask);
	/* The settings files (System Settings, or a person's editor), and the sound cards. */
	int ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	g_autofree char *conf = g4_config_file("");
	g_mkdir_with_parents(conf, 0755);
	int conf_wd = -1, gtk_wd = -1;
	const uint32_t conf_mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE;
	/* (settings.ini: the fonts and icons a person may set there) */
	g_autofree char *gtkconf = g_build_filename(g_get_user_config_dir(), "gtk-3.0", NULL);
	if (ino >= 0) {
		conf_wd = inotify_add_watch(ino, conf, conf_mask);
		g_mkdir_with_parents(gtkconf, 0755);
		gtk_wd = inotify_add_watch(ino, gtkconf, conf_mask);
		g_autofree char *snd = g4_system_path("/dev/snd");
		inotify_add_watch(ino, snd, IN_CREATE | IN_DELETE);
	}
	XSync(dpy, False);

	double input_at = 0, screens_at = 0, sound_at = 0, look_at = 0;   /* when to act, after things settle */
	/* Bluetooth headphones and speakers coming and going: bluealsa's objects, and bluealsa
	 * starting or stopping. GLib's D-Bus hands its signals to the main context, which is
	 * polled below with X and inotify. */
	GMainContext *ctx = g_main_context_default();
	g_main_context_acquire(ctx);
	GDBusConnection *sysbus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
	if (sysbus) {
		g_dbus_connection_signal_subscribe(sysbus, "org.bluealsa", "org.freedesktop.DBus.ObjectManager", NULL,
						   "/org/bluealsa", NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_bluealsa, &sound_at, NULL);
		g_dbus_connection_signal_subscribe(sysbus, "org.freedesktop.DBus", "org.freedesktop.DBus", "NameOwnerChanged",
						   "/org/freedesktop/DBus", "org.bluealsa", G_DBUS_SIGNAL_FLAGS_NONE, on_bluealsa,
						   &sound_at, NULL);
	}
	double wallpaper_at = now_ms() + 20000;   /* (the login window's wallpaper: once the session has settled) */
	gboolean tint_due = FALSE;
	time_t tint_minute = time(NULL) / 60;
	while (!stop) {
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			if (e.type == GenericEvent && e.xcookie.extension == xi_opcode && XGetEventData(dpy, &e.xcookie)) {
				if (e.xcookie.evtype == XI_HierarchyChanged) {
					XIHierarchyEvent *h = e.xcookie.data;
					if (h->flags & (XISlaveAdded | XIDeviceEnabled | XISlaveAttached))
						input_at = now_ms() + 400;
				}
				XFreeEventData(dpy, &e.xcookie);
			} else if (e.type == SelectionClear && e.xselectionclear.selection == xs_selection && xs_owner) {
				/* another manager took over: it serves the settings now */
				xs_owner = FALSE;
				say("another XSETTINGS manager took over");
			} else if (rr && (e.type == rr_event + RRScreenChangeNotify || e.type == rr_event + RRNotify)) {
				XRRUpdateConfiguration(&e);
				screens_at = now_ms() + 500;
				wallpaper_at = now_ms() + 5000;
			}
		}
		double t = now_ms();
		if (input_at && t >= input_at) {
			input_at = 0;
			apply_input(TRUE);
		}
		if (screens_at && t >= screens_at) {
			screens_at = 0;
			screens_changed(FALSE);
		}
		if (sound_at && t >= sound_at) {
			sound_at = 0;
			apply_sound();
		}
		if (look_at && t >= look_at) {
			look_at = 0;
			apply_look();
		}
		if (wallpaper_at && t >= wallpaper_at) {
			wallpaper_at = 0;
			login_wallpaper();
		}
		/* The night tint: when its settings change, and at each new minute. */
		if (tint_due || time(NULL) / 60 != tint_minute) {
			tint_due = FALSE;
			tint_minute = time(NULL) / 60;
			apply_tint(FALSE);
			/* Auto's sunset or sunrise (checked on the minute the tint wakes for anyway;
			 * and each hour, in case the time zone changed) */
			if (xs_owner && ((auto_next && time(NULL) >= auto_next) || tint_minute % 60 == 0))
				apply_look();
		}
		XFlush(dpy);

		/* Asleep until X has something, a file changes, something above is due, or the
		 * next minute (the night tint's hours). */
		time_t wall = time(NULL);
		double timeout = (60 - wall % 60) * 1000.0 + 50;
		double due[] = {input_at, screens_at, sound_at, look_at, wallpaper_at};
		for (int i = 0; i < 5; i++)
			if (due[i])
				timeout = MIN(timeout, MAX(due[i] - now_ms(), 0));
		gint gprio = 0, gtimeout = -1;
		GPollFD gfds[16];
		g_main_context_prepare(ctx, &gprio);
		int ng = MIN(g_main_context_query(ctx, gprio, &gtimeout, gfds, G_N_ELEMENTS(gfds)), (int)G_N_ELEMENTS(gfds));
		if (gtimeout >= 0)
			timeout = MIN(timeout, gtimeout);
		struct pollfd fds[2 + G_N_ELEMENTS(gfds)] = {{.fd = ConnectionNumber(dpy), .events = POLLIN}, {.fd = ino, .events = POLLIN}};
		for (int i = 0; i < ng; i++)
			fds[2 + i] = (struct pollfd){.fd = gfds[i].fd, .events = gfds[i].events};
		int polled = poll(fds, 2 + ng, (int)timeout), poll_error = errno;
		for (int i = 0; i < ng; i++)
			gfds[i].revents = polled > 0 ? fds[2 + i].revents : 0;
		g_main_context_check(ctx, gprio, gfds, ng);
		g_main_context_dispatch(ctx);
		if (polled < 0 && poll_error != EINTR)
			break;
		if (ino >= 0 && (fds[1].revents & POLLIN)) {
			char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
			ssize_t n;
			while ((n = read(ino, buf, sizeof buf)) > 0)
				for (char *p = buf; p < buf + n;) {
					struct inotify_event *ie = (struct inotify_event *)p;
					const char *name = ie->len ? ie->name : "";
					if ((ie->mask & IN_IGNORED) && (ie->wd == conf_wd || ie->wd == gtk_wd)) {
						/* The folder itself was taken away (its watch goes with it): made again and
						 * watched again, and what was in it read afresh (gone: the defaults). */
						gboolean ours = ie->wd == conf_wd;
						g_mkdir_with_parents(ours ? conf : gtkconf, 0755);
						if (ours) {
							conf_wd = inotify_add_watch(ino, conf, conf_mask);
							input_at = sound_at = now_ms() + 100;
							tint_due = TRUE;
						} else {
							gtk_wd = inotify_add_watch(ino, gtkconf, conf_mask);
						}
						look_at = now_ms() + 50;
					} else if (ie->wd == gtk_wd) {
						if (!strcmp(name, "settings.ini"))
							look_at = now_ms() + 50;
					} else if (!strcmp(name, "appearance"))
						look_at = now_ms() + 20;
					else if (!strcmp(name, "input"))
						input_at = now_ms() + 100;
					else if (!strcmp(name, "displays"))
						tint_due = TRUE;
					else if (!strcmp(name, "wallpaper"))
						wallpaper_at = now_ms() + 2000;
					else if (!strcmp(name, "sound") || g_str_has_prefix(name, "control"))
						sound_at = now_ms() + (g_str_has_prefix(name, "control") ? 1500 : 100);
					p += sizeof *ie + ie->len;
				}
		}
		if (fds[0].revents & (POLLHUP | POLLERR))
			break;   /* X has gone: the session is over */
	}
	XCloseDisplay(dpy);
	return 0;
}
