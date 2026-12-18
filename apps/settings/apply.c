/* SPDX-License-Identifier: GPL-2.0-or-later */
/* apply.c: applying the settings X forgets at logout (apply.h says which). */
#define _GNU_SOURCE
#include "apply.h"

#include <stdio.h>          /* (before XKBrules.h, which needs FILE) */
#include <X11/Xatom.h>
#include <X11/XKBlib.h>
#include <X11/extensions/XInput2.h>
#include <X11/extensions/XKBrules.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <gio/gio.h>
#include <glib/gstdio.h>

char *g4_config_file(const char *name)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", name, NULL);
}

char *g4_system_path(const char *path)
{
	const char *root = g_getenv("G4_SETTINGS_ROOT");      /* (the tests' pretend system) */
	return root && *root ? g_build_filename(root, path, NULL) : g_strdup(path);
}

/* ---- X's errors: noted, not fatal ---- */

static int x_error;
static int on_x_error(Display *d, XErrorEvent *e) { (void)d; x_error = e->error_code; return 0; }
static int (*old_handler)(Display *, XErrorEvent *);
static void trap_on(Display *d) { XSync(d, False); x_error = 0; old_handler = XSetErrorHandler(on_x_error); }
static int trap_off(Display *d) { XSync(d, False); XSetErrorHandler(old_handler); return x_error; }

/* ------------------------------------------------------------ Keyboard -- */

/* g4-setup's keyboards (branding/system/g4-setup, set_keyboard): the same names, so the
 * login screen's layout and this account's can be the same one. */
const KeyLayout key_layouts[] = {
	{"nz-mac", "New Zealand", "nz", NULL},
	{"gb-mac", "British (Mac keyboard)", "gb", "mac"},
	{"gb", "British", "gb", NULL},
	{"us-mac", "U.S. (Mac keyboard)", "us", "mac"},
	{"us", "U.S.", "us", NULL},
	{"de-mac", "German (Mac keyboard)", "de", "mac"},
	{"fr-mac", "French (Mac keyboard)", "fr", "mac"},
	{"es-mac", "Spanish (Mac keyboard)", "es", "mac"},
	{"it-mac", "Italian (Mac keyboard)", "it", "mac"},
};
const int n_key_layouts = G_N_ELEMENTS(key_layouts);

const KeyLayout *key_layout_named(const char *name)
{
	for (int i = 0; name && i < n_key_layouts; i++)
		if (!strcmp(key_layouts[i].name, name))
			return &key_layouts[i];
	return NULL;
}

#define INPUT_HEADER \
	"# Keyboard & Trackpad, from System Settings. g4-settingsd applies these at each\n" \
	"# login; settings not here are left as X and /etc/X11/xorg.conf.d set them.\n"

void input_prefs_load(InputPrefs *p)
{
	*p = (InputPrefs){.repeat = TRUE, .repeat_delay = 660, .repeat_rate = 25, .tap_to_click = TRUE};
	g_autofree char *f = g4_config_file("input");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	const char *v = kv_get(kv, "layout");
	if (v && key_layout_named(v)) {
		g_strlcpy(p->layout, v, sizeof p->layout);
		p->set |= PREF_LAYOUT;
	}
	if (kv_get(kv, "repeat") || kv_get(kv, "repeat-delay") || kv_get(kv, "repeat-rate")) {
		p->set |= PREF_REPEAT;
		p->repeat = kv_get_bool(kv, "repeat", TRUE);
		p->repeat_delay = CLAMP(kv_get_int(kv, "repeat-delay", 660), 100, 3000);
		p->repeat_rate = CLAMP(kv_get_int(kv, "repeat-rate", 25), 1, 100);
	}
	if (kv_get(kv, "tap-to-click")) {
		p->set |= PREF_TAP;
		p->tap_to_click = kv_get_bool(kv, "tap-to-click", TRUE);
	}
	if (kv_get(kv, "tracking-speed")) {
		p->set |= PREF_SPEED;
		p->tracking_speed = CLAMP(kv_get_int(kv, "tracking-speed", 0), -100, 100);
	}
	if (kv_get(kv, "natural-scrolling")) {
		p->set |= PREF_NATURAL;
		p->natural_scrolling = kv_get_bool(kv, "natural-scrolling", FALSE);
	}
}

gboolean input_prefs_save(const InputPrefs *p)
{
	g_autofree char *f = g4_config_file("input");
	g_autoptr(KvFile) kv = kv_load(f, INPUT_HEADER);
	if (p->set & PREF_LAYOUT)
		kv_set(kv, "layout", p->layout);
	if (p->set & PREF_REPEAT) {
		kv_set_bool(kv, "repeat", p->repeat);
		kv_set_int(kv, "repeat-delay", p->repeat_delay);
		kv_set_int(kv, "repeat-rate", p->repeat_rate);
	}
	if (p->set & PREF_TAP)
		kv_set_bool(kv, "tap-to-click", p->tap_to_click);
	if (p->set & PREF_SPEED)
		kv_set_int(kv, "tracking-speed", p->tracking_speed);
	if (p->set & PREF_NATURAL)
		kv_set_bool(kv, "natural-scrolling", p->natural_scrolling);
	return kv_save(kv);
}

void apply_keyboard_repeat(Display *dpy, const InputPrefs *p)
{
	trap_on(dpy);
	XkbSetAutoRepeatRate(dpy, XkbUseCoreKbd, (unsigned)p->repeat_delay, (unsigned)(1000 / MAX(p->repeat_rate, 1)));
	XkbChangeEnabledControls(dpy, XkbUseCoreKbd, XkbRepeatKeysMask, p->repeat ? XkbRepeatKeysMask : 0);
	trap_off(dpy);
}

/* The keyboard's layout, as setxkbmap sets it: the rules X uses (evdev) turn the
 * model, layout, variant and options into the keymap's parts, which X then loads
 * (for every keyboard), and the root window's _XKB_RULES_NAMES says what was chosen.
 * The model and options stay as they were. */
gboolean apply_keyboard_layout(Display *dpy, const char *name)
{
	const KeyLayout *k = key_layout_named(name);
	if (!k)
		return FALSE;
	char *rules_name = NULL;
	XkbRF_VarDefsRec defs = {0};
	if (!XkbRF_GetNamesProp(dpy, &rules_name, &defs) || !rules_name)
		rules_name = strdup("evdev");
	gboolean ok = FALSE;
	char *old_layout = defs.layout, *old_variant = defs.variant;
	defs.layout = (char *)k->xkb_layout;
	defs.variant = (char *)k->xkb_variant;
	if (!defs.model)
		defs.model = strdup("pc105");
	char path[PATH_MAX];
	snprintf(path, sizeof path, "/usr/share/X11/xkb/rules/%s", strchr(rules_name, '/') ? "evdev" : rules_name);
	XkbRF_RulesPtr rules = XkbRF_Load(path, "C", True, True);
	if (rules) {
		XkbComponentNamesRec names = {0};
		if (XkbRF_GetComponents(rules, &defs, &names)) {
			trap_on(dpy);
			XkbDescPtr xkb = XkbGetKeyboardByName(dpy, XkbUseCoreKbd, &names, XkbGBN_AllComponentsMask,
							      XkbGBN_AllComponentsMask & ~XkbGBN_GeometryMask, True);
			if (xkb) {
				XkbRF_SetNamesProp(dpy, rules_name, &defs);
				XkbFreeKeyboard(xkb, XkbAllComponentsMask, True);
				ok = TRUE;
			}
			ok = trap_off(dpy) == 0 && ok;
		}
		free(names.keymap);
		free(names.keycodes);
		free(names.types);
		free(names.compat);
		free(names.symbols);
		free(names.geometry);
		XkbRF_Free(rules, True);
	}
	defs.layout = old_layout;
	defs.variant = old_variant;
	free(defs.model);
	free(defs.layout);
	free(defs.variant);
	free(defs.options);
	free(rules_name);
	return ok;
}

char *current_xkb_layout(Display *dpy)
{
	char *rules_name = NULL;
	XkbRF_VarDefsRec defs = {0};
	char *out = NULL;
	if (XkbRF_GetNamesProp(dpy, &rules_name, &defs) && defs.layout)
		out = defs.variant && *defs.variant ? g_strdup_printf("%s(%s)", defs.layout, defs.variant) : g_strdup(defs.layout);
	free(rules_name);
	free(defs.model);
	free(defs.layout);
	free(defs.variant);
	free(defs.options);
	return out;
}

/* ------------------------------------------------- Trackpads and mice -- */

/* libinput's properties (xf86-input-libinput), set through XInput 2 on each pointing
 * device that has them: trackpads have tapping; anything that moves the pointer has
 * an acceleration speed; anything that scrolls has natural scrolling. */
static gboolean has_prop(Display *dpy, int dev, Atom prop)
{
	int n = 0;
	Atom *props = XIListProperties(dpy, dev, &n);
	gboolean yes = FALSE;
	for (int i = 0; i < n && !yes; i++)
		yes = props[i] == prop;
	if (props)
		XFree(props);
	return yes;
}

static void set_u8(Display *dpy, int dev, Atom prop, unsigned char v)
{
	XIChangeProperty(dpy, dev, prop, XA_INTEGER, 8, XIPropModeReplace, &v, 1);
}

/* XInput 2's 32-bit properties are 32 bits each (not longs, as core X's are). */
static void set_float(Display *dpy, int dev, Atom prop, float v)
{
	Atom f = XInternAtom(dpy, "FLOAT", False);
	XIChangeProperty(dpy, dev, prop, f, 32, XIPropModeReplace, (unsigned char *)&v, 1);
}

static gboolean get_prop(Display *dpy, int dev, Atom prop, int want_format, void *out)
{
	Atom type;
	int format;
	unsigned long n, left;
	unsigned char *data = NULL;
	gboolean ok = XIGetProperty(dpy, dev, prop, 0, 1, False, AnyPropertyType, &type, &format, &n, &left, &data) == Success &&
		      data && n >= 1 && format == want_format;
	if (ok)
		memcpy(out, data, want_format / 8);
	if (data)
		XFree(data);
	return ok;
}

typedef struct {
	Atom tap, accel, natural;
} Props;

/* XInput 2, asked for at the newest version we know: a connection can't go back to an
 * older one than it already has (GTK's asks for 2.3 or 2.4), or X says BadValue. */
static gboolean have_xi2(Display *dpy)
{
	int op, ev, err, major = 2, minor = 4;
	return XQueryExtension(dpy, "XInputExtension", &op, &ev, &err) && XIQueryVersion(dpy, &major, &minor) == Success;
}

static gboolean props_find(Display *dpy, Props *p)
{
	/* Only if the X server knows them already: no libinput, none to set. */
	p->tap = XInternAtom(dpy, "libinput Tapping Enabled", True);
	p->accel = XInternAtom(dpy, "libinput Accel Speed", True);
	p->natural = XInternAtom(dpy, "libinput Natural Scrolling Enabled", True);
	return p->tap || p->accel || p->natural;
}

/* The ADB trackpad of every G4 laptop before 2005: to libinput a plain mouse (no
 * tapping property), its tapping is set inside the trackpad, which pbbuttonsd does
 * (TPMode: 0 no tapping, 1 tap, 2 tap and drag, as /etc/pbbuttonsd.cnf has it, 3 drag
 * lock). Any user may change it through pbbcmd (pbbuttonsd guards only what could give
 * root); it lasts until pbbuttonsd starts again, and g4-settingsd sets it at each
 * login. Looked for only where the kernel has an ADB mouse, and taken for a trackpad
 * only where pbbuttonsd says it is one (not SYSINFO_PB_USB_TPAD). */
#define PBB_USB_TRACKPAD 0x100

static gboolean have_adb_mouse(void)
{
	g_autofree char *path = g4_system_path("/proc/bus/input/devices"), *text = NULL;
	return g_file_get_contents(path, &text, NULL, NULL) && strstr(text, "N: Name=\"ADB mouse\"");
}

static gboolean pbbcmd(const char *const *args, char **out)
{
	int status = 0;
	return g_spawn_sync(NULL, (char **)args, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL | (out ? 0 : G_SPAWN_STDOUT_TO_DEV_NULL),
			    NULL, NULL, out, NULL, &status, NULL) &&
	       g_spawn_check_wait_status(status, NULL);
}

/* What pbbuttonsd last said, kept for a second: the pane asks twice as it opens, and
 * each answer takes pbbuttonsd a tenth of a second or so. */
static struct { gint64 at; int mode; gboolean notap; } adb_asked;

/* The ADB trackpad's TPMode, or -1: none, or pbbuttonsd not there to ask; and whether
 * pbbuttonsd ignores taps while keys are typed (NoTapTyping). */
static int adb_trackpad_mode(gboolean *no_taps_typing)
{
	gint64 now = g_get_monotonic_time();
	if (!adb_asked.at || now - adb_asked.at > G_USEC_PER_SEC) {
		const char *args[] = {"pbbcmd", "query", "SYSINFO", "TPMode", "NoTapTyping", NULL};
		g_autofree char *out = NULL;
		long info, mode, notap = 0;
		adb_asked.mode = -1;
		adb_asked.notap = FALSE;
		if (have_adb_mouse() && pbbcmd(args, &out) && out &&
		    sscanf(out, "%ld %ld %ld", &info, &mode, &notap) >= 2 && !(info & PBB_USB_TRACKPAD) && mode >= 0) {
			adb_asked.mode = (int)mode;
			adb_asked.notap = notap != 0;
		}
		adb_asked.at = now;
	}
	if (no_taps_typing)
		*no_taps_typing = adb_asked.notap;
	return adb_asked.mode;
}

static void adb_trackpad_tap(gboolean tap)
{
	const char *args[] = {"pbbcmd", "config", "TPMode", tap ? "2" : "0", NULL};
	pbbcmd(args, NULL);
	adb_asked.at = 0;       /* ask again next time */
}

void apply_pointers(Display *dpy, const InputPrefs *p, PointerReport *report)
{
	PointerReport r = {0};
	Props a;
	int adb = adb_trackpad_mode(&r.adb_no_taps_typing);
	if (adb >= 0) {
		r.adb_trackpad = TRUE;
		/* Only a change: tap, tap and drag, or drag lock all count as tapping on. */
		if ((p->set & PREF_TAP) && (adb != 0) != (p->tap_to_click != 0))
			adb_trackpad_tap(p->tap_to_click);
	}
	if (!have_xi2(dpy) || !props_find(dpy, &a)) {
		if (report)
			*report = r;
		return;
	}
	int n = 0;
	XIDeviceInfo *info = XIQueryDevice(dpy, XIAllDevices, &n);
	trap_on(dpy);
	for (int i = 0; i < n; i++) {
		XIDeviceInfo *d = &info[i];
		if ((d->use != XISlavePointer && d->use != XIFloatingSlave) || !d->enabled)
			continue;
		if (a.tap && has_prop(dpy, d->deviceid, a.tap)) {
			if (!r.touchpads++)
				g_strlcpy(r.touchpad_name, d->name, sizeof r.touchpad_name);
			if (p->set & PREF_TAP)
				set_u8(dpy, d->deviceid, a.tap, p->tap_to_click);
		}
		if (a.accel && has_prop(dpy, d->deviceid, a.accel)) {
			r.pointers++;
			if (p->set & PREF_SPEED)
				set_float(dpy, d->deviceid, a.accel, p->tracking_speed / 100.0f);
		}
		if (a.natural && has_prop(dpy, d->deviceid, a.natural) && (p->set & PREF_NATURAL))
			set_u8(dpy, d->deviceid, a.natural, p->natural_scrolling);
	}
	trap_off(dpy);
	XIFreeDeviceInfo(info);
	if (report)
		*report = r;
}

void input_current(Display *dpy, InputPrefs *p)
{
	unsigned delay = 660, interval = 40;
	if (XkbGetAutoRepeatRate(dpy, XkbUseCoreKbd, &delay, &interval)) {
		p->repeat_delay = (int)delay;
		p->repeat_rate = interval ? (int)lround(1000.0 / interval) : 25;
	}
	XkbDescPtr xkb = XkbAllocKeyboard();
	if (xkb) {
		if (XkbGetControls(dpy, XkbAllControlsMask, xkb) == Success && xkb->ctrls)
			p->repeat = (xkb->ctrls->enabled_ctrls & XkbRepeatKeysMask) != 0;
		XkbFreeKeyboard(xkb, 0, True);
	}
	/* An ADB trackpad's tapping, from pbbuttonsd (a USB one's, from libinput, below). */
	int adb = adb_trackpad_mode(NULL);
	if (adb >= 0)
		p->tap_to_click = adb != 0;
	Props a;
	if (!have_xi2(dpy) || !props_find(dpy, &a))
		return;
	int n = 0;
	XIDeviceInfo *info = XIQueryDevice(dpy, XIAllDevices, &n);
	gboolean got_tap = FALSE, got_accel = FALSE, got_natural = FALSE;
	trap_on(dpy);
	for (int i = 0; i < n; i++) {
		XIDeviceInfo *d = &info[i];
		if ((d->use != XISlavePointer && d->use != XIFloatingSlave) || !d->enabled)
			continue;
		unsigned char u8;
		float f;
		/* A trackpad's own settings first: they're the ones the pane is about. */
		gboolean pad = a.tap && get_prop(dpy, d->deviceid, a.tap, 8, &u8);
		if (pad && !got_tap) {
			p->tap_to_click = u8 != 0;
			got_tap = TRUE;
		}
		if (a.accel && (pad || !got_accel) && get_prop(dpy, d->deviceid, a.accel, 32, &f)) {
			p->tracking_speed = (int)lround(CLAMP(f, -1, 1) * 100);
			got_accel = TRUE;
		}
		if (a.natural && (pad || !got_natural) && get_prop(dpy, d->deviceid, a.natural, 8, &u8)) {
			p->natural_scrolling = u8 != 0;
			got_natural = TRUE;
		}
	}
	trap_off(dpy);
	XIFreeDeviceInfo(info);
}

/* --------------------------------------------------------- The alert bell -- */

int alert_volume_load(void)
{
	g_autofree char *f = g4_config_file("sound");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	return kv_get(kv, "alert-volume") ? CLAMP(kv_get_int(kv, "alert-volume", 50), 0, 100) : -1;
}

void apply_bell(Display *dpy, int percent)
{
	XKeyboardControl kc = {.bell_percent = CLAMP(percent, 0, 100)};
	trap_on(dpy);
	XChangeKeyboardControl(dpy, KBBellPercent, &kc);
	trap_off(dpy);
}

#define ASOUNDRC_MARK "# The sound output, from System Settings"

static char *asoundrc_path(void) { return g_build_filename(g_get_home_dir(), ".asoundrc", NULL); }

char *sound_output_wanted(void)
{
	g_autofree char *f = g4_config_file("sound");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	const char *v = kv_get(kv, "output");
	return v && *v ? g_strdup(v) : NULL;
}

gboolean sound_asoundrc_ours(void)
{
	g_autofree char *f = asoundrc_path(), *text = NULL;
	return !g_file_test(f, G_FILE_TEST_EXISTS) ||
	       (g_file_get_contents(f, &text, NULL, NULL) && g_str_has_prefix(text, ASOUNDRC_MARK));
}

char *sound_output_current(void)
{
	g_autofree char *f = asoundrc_path(), *text = NULL;
	if (!g_file_get_contents(f, &text, NULL, NULL) || !g_str_has_prefix(text, ASOUNDRC_MARK))
		return NULL;
	const char *p = strstr(text, "defaults.pcm.card \"");
	if (!p)
		return NULL;
	p += strlen("defaults.pcm.card \"");
	const char *end = strchr(p, '"');
	return end ? g_strndup(p, end - p) : NULL;
}

/* A card's id is letters, digits and _ (ALSA makes them so): nothing that could
 * break out of the quotes. */
static gboolean plain_id(const char *id)
{
	if (!id || !*id || strlen(id) > 32)
		return FALSE;
	for (const char *c = id; *c; c++)
		if (!g_ascii_isalnum(*c) && *c != '_' && *c != '-')
			return FALSE;
	return TRUE;
}

gboolean sound_card_present(const char *id)
{
	g_autofree char *dir = g4_system_path("/proc/asound");
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));) {
		if (!g_str_has_prefix(n, "card") || !g_ascii_isdigit(n[4]))
			continue;
		g_autofree char *f = g_build_filename(dir, n, "id", NULL), *text = NULL;
		if (g_file_get_contents(f, &text, NULL, NULL) && !strcmp(g_strstrip(text), id))
			return TRUE;
	}
	return FALSE;
}

gboolean sound_output_write(const char *id)
{
	g_autofree char *f = asoundrc_path();
	if (!sound_asoundrc_ours())
		return FALSE;
	if (!id)
		return g_unlink(f) == 0 || !g_file_test(f, G_FILE_TEST_EXISTS);
	if (!plain_id(id))
		return FALSE;
	g_autofree char *text = g_strdup_printf(ASOUNDRC_MARK " (Sound). It goes away by itself\n"
						"# while that card is unplugged; System Settings leaves alone an .asoundrc it\n"
						"# didn't write.\n"
						"defaults.pcm.card \"%s\"\n"
						"defaults.ctl.card \"%s\"\n", id, id);
	return g_file_set_contents(f, text, -1, NULL);
}

/* ---- Bluetooth ---- */

static gboolean plain_address(const char *a)
{
	if (!a || strlen(a) != 17)
		return FALSE;
	for (int i = 0; i < 17; i++)
		if (i % 3 == 2 ? a[i] != ':' : !g_ascii_isxdigit(a[i]))
			return FALSE;
	return TRUE;
}

static void bt_output_free(gpointer p)
{
	BtOutput *o = p;
	g_free(o->address);
	g_free(o->name);
	g_free(o);
}

static GDBusConnection *system_bus(void)
{
	static GDBusConnection *bus;
	if (!bus)
		bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
	return bus;
}

static int bt_latest_first(gconstpointer a, gconstpointer b)
{
	const BtOutput *x = *(BtOutput *const *)a, *y = *(BtOutput *const *)b;
	return x->sequence < y->sequence ? 1 : x->sequence > y->sequence ? -1 : 0;
}

/* bluealsa's playback PCMs (Mode "sink": the sound goes into the device), one per
 * device, A2DP before a headset's hands-free line. Nothing when bluealsa isn't running. */
GPtrArray *sound_bt_outputs(void)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(bt_output_free);
	GDBusConnection *bus = system_bus();
	if (!bus)
		return out;
	g_autoptr(GVariant) r = g_dbus_connection_call_sync(bus, "org.bluealsa", "/org/bluealsa", "org.freedesktop.DBus.ObjectManager",
							    "GetManagedObjects", NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
							    G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, NULL, NULL);
	if (!r)
		return out;
	g_autoptr(GVariant) objects = g_variant_get_child_value(r, 0);
	GVariantIter it;
	const char *path;
	GVariant *ifaces;
	g_variant_iter_init(&it, objects);
	while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
		g_autoptr(GVariant) pcm = g_variant_lookup_value(ifaces, "org.bluealsa.PCM1", NULL);
		g_variant_unref(ifaces);
		const char *mode = NULL, *transport = NULL, *device = NULL;
		guint32 seq = 0;
		if (!pcm || !g_variant_lookup(pcm, "Mode", "&s", &mode) || strcmp(mode, "sink") ||
		    !g_variant_lookup(pcm, "Transport", "&s", &transport) || !g_variant_lookup(pcm, "Device", "&o", &device))
			continue;
		g_variant_lookup(pcm, "Sequence", "u", &seq);
		guint32 sampling = 0;
		guint8 channels = 0;
		g_variant_lookup(pcm, "Sampling", "u", &sampling);
		g_variant_lookup(pcm, "Channels", "y", &channels);
		gboolean a2dp = g_str_has_prefix(transport, "A2DP");
		/* /org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF */
		const char *dev = strrchr(device, '/');
		if (!dev || !g_str_has_prefix(dev, "/dev_"))
			continue;
		g_autofree char *addr = g_strdup(dev + 5);
		g_strdelimit(addr, "_", ':');
		if (!plain_address(addr))
			continue;
		BtOutput *have = NULL;
		for (guint i = 0; i < out->len; i++)
			if (!strcmp(((BtOutput *)out->pdata[i])->address, addr))
				have = out->pdata[i];
		if (have) {
			if (a2dp && strcmp(have->profile, "a2dp")) {
				have->profile = "a2dp";
				have->sequence = seq;
				have->sampling = sampling;
				have->channels = channels;
			}
			continue;
		}
		BtOutput *o = g_new0(BtOutput, 1);
		o->address = g_steal_pointer(&addr);
		o->profile = a2dp ? "a2dp" : "sco";
		o->sequence = seq;
		o->sampling = sampling;
		o->channels = channels;
		g_autoptr(GVariant) alias = g_dbus_connection_call_sync(bus, "org.bluez", device, "org.freedesktop.DBus.Properties", "Get",
									g_variant_new("(ss)", "org.bluez.Device1", "Alias"),
									G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000,
									NULL, NULL);
		g_autoptr(GVariant) v = alias ? g_variant_get_child_value(alias, 0) : NULL;
		g_autoptr(GVariant) s = v ? g_variant_get_variant(v) : NULL;
		o->name = s && g_variant_is_of_type(s, G_VARIANT_TYPE_STRING) ? g_variant_dup_string(s, NULL) : g_strdup(o->address);
		g_ptr_array_add(out, o);
	}
	g_ptr_array_sort(out, bt_latest_first);
	return out;
}

char *sound_bt_current(void)
{
	g_autofree char *f = asoundrc_path(), *text = NULL;
	if (!g_file_get_contents(f, &text, NULL, NULL) || !g_str_has_prefix(text, ASOUNDRC_MARK))
		return NULL;
	const char *p = strstr(text, "\n# bluetooth ");
	if (!p)
		return NULL;
	g_autofree char *addr = g_strndup(p + strlen("\n# bluetooth "), 17);
	return plain_address(addr) ? g_steal_pointer(&addr) : NULL;
}

/* What ~/.asoundrc says for a Bluetooth output. The plug in front takes any format and
 * rate to the link's own: bluealsa would otherwise try to set the link up again at the
 * rate a program asks for (44.1 kHz music on a link made at 48), and BlueZ refuses that
 * while the link is up, so the program got no sound at all. */
static char *bt_asoundrc_text(const BtOutput *o)
{
	if (!plain_address(o->address))
		return NULL;
	/* Its name only in a comment, and only what can't break out of one. */
	g_autofree char *name = g_strdup(o->name ? o->name : "");
	for (char *c = name; *c; c++)
		if (*c == '\n' || *c == '\r' || *c == '"' || *c == '\\')
			*c = ' ';
	const char *profile = !g_strcmp0(o->profile, "sco") ? "sco" : "a2dp";
	g_autofree char *fixed = o->sampling ? g_strdup_printf("\t\trate %u\n\t\tchannels %u\n\t\tformat S16_LE\n", o->sampling,
							       o->channels ? o->channels : 2)
					     : g_strdup("");
	return g_strdup_printf(ASOUNDRC_MARK " (Sound): Bluetooth, “%s”.\n"
			       "# g4-settingsd sends the sound here while it's connected, and takes this file\n"
			       "# away when it isn't; System Settings leaves alone an .asoundrc it didn't write.\n"
			       "# bluetooth %s\n"
			       "pcm.!default {\n"
			       "\ttype plug\n"
			       "\tslave {\n"
			       "\t\tpcm {\n"
			       "\t\t\ttype bluealsa\n"
			       "\t\t\tdevice \"%s\"\n"
			       "\t\t\tprofile \"%s\"\n"
			       "\t\t}\n"
			       "%s"
			       "\t}\n"
			       "\thint.description \"%s (Bluetooth)\"\n"
			       "}\n"
			       "ctl.!default {\n"
			       "\ttype bluealsa\n"
			       "\tdevice \"%s\"\n"
			       "}\n",
			       name, o->address, o->address, profile, fixed, name, o->address);
}

gboolean sound_bt_write(const BtOutput *o)
{
	if (!sound_asoundrc_ours() || !plain_address(o->address))
		return FALSE;
	g_autofree char *text = bt_asoundrc_text(o), *f = asoundrc_path(), *now = NULL;
	if (g_file_get_contents(f, &now, NULL, NULL) && !g_strcmp0(now, text))
		return TRUE;            /* (as it is: the volume keys' mixer stays put) */
	return text && g_file_set_contents(f, text, -1, NULL);
}

static gboolean word_in(const char *list, const char *word)
{
	g_auto(GStrv) words = g_strsplit(list ? list : "", " ", -1);
	return word && g_strv_contains((const char *const *)words, word);
}

void sound_bt_choose(const char *address)
{
	g_autofree char *f = g4_config_file("sound");
	g_autoptr(KvFile) kv = kv_load(f, "# Sound, from System Settings (g4-settingsd applies these at each login).\n");
	if (address) {
		kv_set(kv, "bluetooth", address);
		kv_set(kv, "bluetooth-skip", "");
	} else {
		/* A card chosen while Bluetooth is connected: those connected stay out of it. */
		g_autoptr(GPtrArray) bts = sound_bt_outputs();
		GString *skip = g_string_new(NULL);
		for (guint i = 0; i < bts->len; i++)
			g_string_append_printf(skip, "%s%s", skip->len ? " " : "", ((BtOutput *)bts->pdata[i])->address);
		kv_set(kv, "bluetooth-skip", skip->str);
		g_string_free(skip, TRUE);
	}
	kv_save(kv);
}

/* What ~/.asoundrc should say: a Bluetooth output connected (the one chosen, else the
 * latest), unless the sound was moved away from it; else the card chosen while it's
 * plugged in; else nothing (the Mac's own). */
void sound_output_follow(void)
{
	if (!sound_asoundrc_ours())
		return;
	g_autofree char *want = sound_output_wanted(), *now = sound_output_current(), *bt_now = sound_bt_current();
	g_autoptr(GPtrArray) bts = sound_bt_outputs();
	g_autofree char *f = g4_config_file("sound");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	const char *chosen = kv_get(kv, "bluetooth"), *skip = kv_get(kv, "bluetooth-skip");
	/* Those disconnected since leave the skip list: when they come back, the sound follows. */
	if (skip && *skip) {
		GString *keep = g_string_new(NULL);
		g_auto(GStrv) words = g_strsplit(skip, " ", -1);
		for (char **w = words; *w; w++) {
			gboolean on = FALSE;
			for (guint i = 0; i < bts->len; i++)
				on = on || !strcmp(((BtOutput *)bts->pdata[i])->address, *w);
			if (on)
				g_string_append_printf(keep, "%s%s", keep->len ? " " : "", *w);
		}
		if (strcmp(keep->str, skip)) {
			kv_set(kv, "bluetooth-skip", keep->str);
			kv_save(kv);
			skip = kv_get(kv, "bluetooth-skip");
		}
		g_string_free(keep, TRUE);
	}
	const BtOutput *bt = NULL;
	for (guint i = 0; i < bts->len; i++) {
		const BtOutput *o = bts->pdata[i];
		if (word_in(skip, o->address))
			continue;
		if (!bt || !g_strcmp0(o->address, chosen))
			bt = o;
	}
	if (bt) {
		sound_bt_write(bt);     /* (nothing written if it says so already: a new rate, a rewrite) */
	} else if (want && sound_card_present(want)) {
		if (g_strcmp0(want, now) || bt_now)
			sound_output_write(want);
	} else if (now || bt_now) {
		sound_output_write(NULL);
	}
}

/* ------------------------------------------------------------- Screens -- */

gboolean output_is_builtin(const char *name)
{
	const char *test = g_getenv("G4_SETTINGS_BUILTIN");
	if (test && *test)
		return !strcmp(name, test);
	return g_str_has_prefix(name, "LVDS") || g_str_has_prefix(name, "eDP") || g_str_has_prefix(name, "DSI") ||
	       g_str_has_prefix(name, "panel");
}

double mode_rate(const XRRModeInfo *m)
{
	double v = m->vTotal;
	if (m->modeFlags & RR_DoubleScan)
		v *= 2;
	if (m->modeFlags & RR_Interlace)
		v /= 2;
	return m->hTotal && v ? m->dotClock / (m->hTotal * v) : 0;
}

const XRRModeInfo *mode_info(XRRScreenResources *res, RRMode id)
{
	for (int i = 0; i < res->nmode; i++)
		if (res->modes[i].id == id)
			return &res->modes[i];
	return NULL;
}

RRMode find_mode(XRRScreenResources *res, XRROutputInfo *o, int w, int h, double rate)
{
	RRMode best = None;
	double best_d = 1e9;
	for (int i = 0; i < o->nmode; i++) {
		const XRRModeInfo *m = mode_info(res, o->modes[i]);
		if (!m || (int)m->width != w || (int)m->height != h || (m->modeFlags & RR_Interlace))
			continue;
		/* No rate asked for: the screen's preferred one at this size, else the first. */
		double d = rate > 0 ? fabs(mode_rate(m) - rate) : (i < o->npreferred ? -1 : i);
		if (d < best_d) {
			best_d = d;
			best = m->id;
		}
	}
	return best;
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

char *connected_key(Display *dpy, XRRScreenResources *res)
{
	GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
	for (int i = 0; i < res->noutput; i++) {
		XRROutputInfo *o = XRRGetOutputInfo(dpy, res, res->outputs[i]);
		if (o && o->connection == RR_Connected)
			g_ptr_array_add(names, g_strdup(o->name));
		if (o)
			XRRFreeOutputInfo(o);
	}
	qsort(names->pdata, names->len, sizeof(char *), by_name);
	g_ptr_array_add(names, NULL);
	char *key = g_strjoinv(" ", (char **)names->pdata);
	g_ptr_array_unref(names);
	return key;
}

void layout_current(Display *dpy, XRRScreenResources *res, ScreenLayout *out)
{
	memset(out, 0, sizeof *out);
	RROutput primary = XRRGetOutputPrimary(dpy, DefaultRootWindow(dpy));
	for (int i = 0; i < res->noutput && out->n < (int)G_N_ELEMENTS(out->s); i++) {
		XRROutputInfo *o = XRRGetOutputInfo(dpy, res, res->outputs[i]);
		if (!o)
			continue;
		if (o->connection == RR_Connected) {
			ScreenPlace *s = &out->s[out->n++];
			g_strlcpy(s->name, o->name, sizeof s->name);
			s->primary = res->outputs[i] == primary;
			if (o->crtc) {
				XRRCrtcInfo *c = XRRGetCrtcInfo(dpy, res, o->crtc);
				const XRRModeInfo *m = c ? mode_info(res, c->mode) : NULL;
				if (c && m) {
					s->on = TRUE;
					s->w = (int)m->width;
					s->h = (int)m->height;
					s->rate = mode_rate(m);
					s->x = c->x;
					s->y = c->y;
				}
				if (c)
					XRRFreeCrtcInfo(c);
			}
		}
		XRRFreeOutputInfo(o);
	}
}

/* Put the screens so, as xrandr does: the CRTCs that change are turned off first
 * (so none is outside the screen while it's resized), the screen is made the size
 * of them all, then each is set. Under a server grab: other programs see only the
 * end. A CRTC is the part of the graphics chip that scans out one screen; each
 * output keeps its own if it has one, else takes a free one it can use. */
gboolean layout_apply(Display *dpy, const ScreenLayout *l, char **error)
{
	Window root = DefaultRootWindow(dpy);
	XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, root);
	if (!res) {
		*error = g_strdup("X has no screens to arrange (no RandR).");
		return FALSE;
	}
	struct {
		RROutput id;
		XRROutputInfo *info;
		RRMode mode;
		RRCrtc crtc;
		int x, y;
	} want[8];
	int n = 0, minx = INT_MAX, miny = INT_MAX, maxx = 0, maxy = 0;
	gboolean ok = TRUE;
	for (int i = 0; i < l->n; i++) {
		RROutput id = None;
		XRROutputInfo *o = NULL;
		for (int k = 0; k < res->noutput && !id; k++) {
			XRROutputInfo *t = XRRGetOutputInfo(dpy, res, res->outputs[k]);
			if (t && !strcmp(t->name, l->s[i].name)) {
				id = res->outputs[k];
				o = t;
			} else if (t) {
				XRRFreeOutputInfo(t);
			}
		}
		if (!id)
			continue;
		want[n].id = id;
		want[n].info = o;
		want[n].mode = l->s[i].on ? find_mode(res, o, l->s[i].w, l->s[i].h, l->s[i].rate) : None;
		want[n].crtc = None;
		want[n].x = l->s[i].x;
		want[n].y = l->s[i].y;
		if (l->s[i].on && !want[n].mode) {
			*error = g_strdup_printf("%s can't show %d × %d.", l->s[i].name, l->s[i].w, l->s[i].h);
			ok = FALSE;
		}
		if (want[n].mode) {
			const XRRModeInfo *m = mode_info(res, want[n].mode);
			minx = MIN(minx, want[n].x);
			miny = MIN(miny, want[n].y);
			maxx = MAX(maxx, want[n].x + (int)m->width);
			maxy = MAX(maxy, want[n].y + (int)m->height);
		}
		n++;
	}
	if (ok && minx == INT_MAX) {
		*error = g_strdup("At least one screen must stay on.");
		ok = FALSE;
	}
	/* The top-left screen at 0,0. */
	int sw = maxx - minx, sh = maxy - miny;
	int min_w, min_h, max_w, max_h;
	if (ok && XRRGetScreenSizeRange(dpy, root, &min_w, &min_h, &max_w, &max_h) && (sw > max_w || sh > max_h)) {
		*error = g_strdup_printf("Together the screens would be %d × %d, and this graphics chip can drive at most %d × %d. "
					 "Choose smaller sizes, or put them side by side the other way.", sw, sh, max_w, max_h);
		ok = FALSE;
	}
	/* CRTCs: each output's own, if it can keep it; then free ones. */
	gboolean used[64] = {0};
	for (int i = 0; ok && i < n; i++) {
		want[i].x -= minx;
		want[i].y -= miny;
		if (want[i].mode && want[i].info->crtc) {
			for (int c = 0; c < res->ncrtc && c < 64; c++)
				if (res->crtcs[c] == want[i].info->crtc) {
					want[i].crtc = res->crtcs[c];
					used[c] = TRUE;
				}
		}
	}
	for (int i = 0; ok && i < n; i++) {
		if (!want[i].mode || want[i].crtc)
			continue;
		for (int k = 0; k < want[i].info->ncrtc && !want[i].crtc; k++)
			for (int c = 0; c < res->ncrtc && c < 64; c++) {
				if (res->crtcs[c] != want[i].info->crtcs[k] || used[c])
					continue;
				/* Free: not driving an output that stays on with it. */
				gboolean busy = FALSE;
				for (int j = 0; j < n; j++)
					busy |= j != i && want[j].mode && want[j].info->crtc == res->crtcs[c];
				if (!busy) {
					want[i].crtc = res->crtcs[c];
					used[c] = TRUE;
					break;
				}
			}
		if (!want[i].crtc) {
			*error = g_strdup_printf("The graphics chip has no way left to drive %s.", want[i].info->name);
			ok = FALSE;
		}
	}
	if (ok) {
		XGrabServer(dpy);
		trap_on(dpy);
		/* Off: CRTCs no output keeps, and those that will change. */
		for (int c = 0; c < res->ncrtc; c++) {
			XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy, res, res->crtcs[c]);
			if (!ci)
				continue;
			gboolean keep = FALSE;
			for (int i = 0; i < n; i++)
				if (want[i].crtc == res->crtcs[c])
					keep = ci->mode == want[i].mode && ci->x == want[i].x && ci->y == want[i].y &&
					       ci->noutput == 1 && ci->outputs[0] == want[i].id &&
					       ci->x + (int)ci->width <= sw && ci->y + (int)ci->height <= sh;
			if (ci->mode && !keep)
				XRRSetCrtcConfig(dpy, res, res->crtcs[c], CurrentTime, 0, 0, None, RR_Rotate_0, NULL, 0);
			XRRFreeCrtcInfo(ci);
		}
		int scr = DefaultScreen(dpy);
		if (sw != DisplayWidth(dpy, scr) || sh != DisplayHeight(dpy, scr)) {
			/* The same dots per inch as before. */
			int mmw = DisplayWidth(dpy, scr) ? (int)lround((double)sw * DisplayWidthMM(dpy, scr) / DisplayWidth(dpy, scr)) : sw / 4;
			int mmh = DisplayHeight(dpy, scr) ? (int)lround((double)sh * DisplayHeightMM(dpy, scr) / DisplayHeight(dpy, scr)) : sh / 4;
			XRRSetScreenSize(dpy, root, sw, sh, MAX(mmw, 1), MAX(mmh, 1));
		}
		for (int i = 0; i < n; i++) {
			if (!want[i].mode)
				continue;
			XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy, res, want[i].crtc);
			gboolean same = ci && ci->mode == want[i].mode && ci->x == want[i].x && ci->y == want[i].y &&
					ci->noutput == 1 && ci->outputs[0] == want[i].id;
			if (ci)
				XRRFreeCrtcInfo(ci);
			if (!same && XRRSetCrtcConfig(dpy, res, want[i].crtc, CurrentTime, want[i].x, want[i].y, want[i].mode,
						      RR_Rotate_0, &want[i].id, 1) != RRSetConfigSuccess) {
				*error = g_strdup_printf("X wouldn't set %s to that size.", want[i].info->name);
				ok = FALSE;
			}
		}
		for (int i = 0; i < l->n; i++)
			if (l->s[i].primary)
				for (int k = 0; k < n; k++)
					if (!strcmp(want[k].info->name, l->s[i].name) && want[k].mode)
						XRRSetOutputPrimary(dpy, root, want[k].id);
		int e = trap_off(dpy);
		XUngrabServer(dpy);
		XSync(dpy, False);
		if (e && ok) {
			*error = g_strdup_printf("X refused the arrangement (error %d).", e);
			ok = FALSE;
		}
	}
	for (int i = 0; i < n; i++)
		XRRFreeOutputInfo(want[i].info);
	XRRFreeScreenResources(res);
	return ok;
}

#define DISPLAYS_HEADER "# Displays, from System Settings: the night tint, and how each set of screens was arranged."

static GKeyFile *displays_file(void)
{
	GKeyFile *k = g_key_file_new();
	g_autofree char *f = g4_config_file("displays");
	g_key_file_load_from_file(k, f, G_KEY_FILE_KEEP_COMMENTS, NULL);
	return k;
}

static gboolean displays_save(GKeyFile *k)
{
	g_autofree char *f = g4_config_file("displays"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_autofree char *top = g_key_file_get_comment(k, NULL, NULL, NULL);
	if (!top || !*top)
		g_key_file_set_comment(k, NULL, NULL, DISPLAYS_HEADER + 1, NULL);
	return g_key_file_save_to_file(k, f, NULL);
}

gboolean layout_saved(Display *dpy, XRRScreenResources *res, ScreenLayout *out)
{
	g_autofree char *key = connected_key(dpy, res), *group = g_strdup_printf("Screens %s", key);
	g_autoptr(GKeyFile) k = displays_file();
	if (!*key || !g_key_file_has_group(k, group))
		return FALSE;
	ScreenLayout l = {0};
	g_autofree char *primary = g_key_file_get_string(k, group, "primary", NULL);
	g_auto(GStrv) names = g_strsplit(key, " ", -1);
	for (char **name = names; *name && l.n < (int)G_N_ELEMENTS(l.s); name++) {
		g_autofree char *v = g_key_file_get_string(k, group, *name, NULL);
		if (!v)
			return FALSE;
		ScreenPlace *s = &l.s[l.n++];
		g_strlcpy(s->name, *name, sizeof s->name);
		s->primary = !g_strcmp0(primary, *name);
		if (!strcmp(v, "off"))
			continue;
		char *end;
		s->w = (int)strtol(v, &end, 10);
		if (*end != 'x')
			return FALSE;
		s->h = (int)strtol(end + 1, &end, 10);
		if (*end == '@')
			s->rate = g_ascii_strtod(end + 1, &end);
		if (*end != '+' && *end != '-')
			return FALSE;
		s->x = (int)strtol(end, &end, 10);
		if (*end != '+' && *end != '-')
			return FALSE;
		s->y = (int)strtol(end, &end, 10);
		s->on = s->w > 0 && s->h > 0;
	}
	*out = l;
	return TRUE;
}

void layout_save(Display *dpy, XRRScreenResources *res, const ScreenLayout *l)
{
	g_autofree char *key = connected_key(dpy, res), *group = g_strdup_printf("Screens %s", key);
	if (!*key)
		return;
	g_autoptr(GKeyFile) k = displays_file();
	g_key_file_remove_group(k, group, NULL);
	for (int i = 0; i < l->n; i++) {
		const ScreenPlace *s = &l->s[i];
		char rate[G_ASCII_DTOSTR_BUF_SIZE];
		g_ascii_formatd(rate, sizeof rate, "%.2f", s->rate);
		g_autofree char *v = s->on ? g_strdup_printf("%dx%d@%s%+d%+d", s->w, s->h, rate, s->x, s->y) : g_strdup("off");
		g_key_file_set_string(k, group, s->name, v);
		if (s->primary)
			g_key_file_set_string(k, group, "primary", s->name);
	}
	displays_save(k);
}

/* -------------------------------------------------------- The night tint -- */

static int clock_minutes(const char *s, int fallback)
{
	int h, m;
	if (!s || sscanf(s, "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59)
		return fallback;
	return h * 60 + m;
}

void night_tint_load(NightTint *t)
{
	*t = (NightTint){.mode = 0, .warmth = 50, .from = 21 * 60, .to = 7 * 60};
	g_autoptr(GKeyFile) k = displays_file();
	g_autofree char *mode = g_key_file_get_string(k, "Night Tint", "mode", NULL);
	t->mode = !g_strcmp0(mode, "on") ? 1 : !g_strcmp0(mode, "scheduled") ? 2 : 0;
	if (g_key_file_has_key(k, "Night Tint", "warmth", NULL))
		t->warmth = CLAMP(g_key_file_get_integer(k, "Night Tint", "warmth", NULL), 0, 100);
	g_autofree char *from = g_key_file_get_string(k, "Night Tint", "from", NULL);
	g_autofree char *to = g_key_file_get_string(k, "Night Tint", "to", NULL);
	t->from = clock_minutes(from, t->from);
	t->to = clock_minutes(to, t->to);
}

gboolean night_tint_save(const NightTint *t)
{
	g_autoptr(GKeyFile) k = displays_file();
	static const char *modes[] = {"off", "on", "scheduled"};
	g_key_file_set_string(k, "Night Tint", "mode", modes[CLAMP(t->mode, 0, 2)]);
	g_key_file_set_integer(k, "Night Tint", "warmth", t->warmth);
	char s[8];
	g_snprintf(s, sizeof s, "%02d:%02d", t->from / 60, t->from % 60);
	g_key_file_set_string(k, "Night Tint", "from", s);
	g_snprintf(s, sizeof s, "%02d:%02d", t->to / 60, t->to % 60);
	g_key_file_set_string(k, "Night Tint", "to", s);
	return displays_save(k);
}

gboolean night_tint_wanted(const NightTint *t)
{
	if (t->mode != 2)
		return t->mode == 1;
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	int m = tm.tm_hour * 60 + tm.tm_min;
	/* 21:00 to 07:00 runs past midnight. */
	return t->from <= t->to ? m >= t->from && m < t->to : m >= t->from || m < t->to;
}

/* The colour of light at k kelvin, as red, green and blue from 0 to 1 (Tanner
 * Helland's fit to the black body's colours), as a share of daylight's (6500 K). */
static void kelvin(double k, double rgb[3])
{
	double t = k / 100;
	rgb[0] = t <= 66 ? 255 : 329.698727446 * pow(t - 60, -0.1332047592);
	rgb[1] = t <= 66 ? 99.4708025861 * log(t) - 161.1195681661 : 288.1221695283 * pow(t - 60, -0.0755148492);
	rgb[2] = t >= 66 ? 255 : t <= 19 ? 0 : 138.5177312231 * log(t - 10) - 305.0447927307;
	for (int i = 0; i < 3; i++)
		rgb[i] = CLAMP(rgb[i] / 255, 0, 1);
}

/* Each screen's colours, through its CRTC's gamma ramp: warmer by warmth (from
 * daylight, 6500 K, to candlelight-ish 3000 K at 100), or straight again. */
void apply_night_tint(Display *dpy, gboolean on, int warmth)
{
	double day[3], want[3] = {1, 1, 1};
	if (on) {
		kelvin(6500, day);
		kelvin(6500 - CLAMP(warmth, 0, 100) * 35, want);
		for (int i = 0; i < 3; i++)
			want[i] = MIN(1, want[i] / day[i]);
	}
	XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, DefaultRootWindow(dpy));
	if (!res)
		return;
	trap_on(dpy);
	for (int c = 0; c < res->ncrtc; c++) {
		int size = XRRGetCrtcGammaSize(dpy, res->crtcs[c]);
		if (size < 2)
			continue;
		XRRCrtcGamma *g = XRRAllocGamma(size);
		for (int i = 0; i < size; i++) {
			double v = (double)i / (size - 1) * 65535;
			g->red[i] = (unsigned short)lround(v * want[0]);
			g->green[i] = (unsigned short)lround(v * want[1]);
			g->blue[i] = (unsigned short)lround(v * want[2]);
		}
		XRRSetCrtcGamma(dpy, res->crtcs[c], g);
		XRRFreeGamma(g);
	}
	trap_off(dpy);
	XRRFreeScreenResources(res);
}
