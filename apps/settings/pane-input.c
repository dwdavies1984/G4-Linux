/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Keyboard & Trackpad: key repeat (XKB), the keyboard's layout (as setxkbmap sets it,
 * through XKB's rules), and the trackpad's tap to click, tracking speed and natural
 * scrolling (libinput's properties through XInput 2). Each applies at once, and is
 * kept in ~/.config/g4linux/input for g4-settingsd to apply at each login (apply.c).
 *
 * The login screen keeps the system's layout (/etc/X11/xorg.conf.d/00-keyboard.conf,
 * which g4-setup writes); "Use at the Login Screen Too" sets that, through the helper. */
#define _GNU_SOURCE
#include "settings.h"
#include "apply.h"

#include <gdk/gdkx.h>
#include <string.h>

static Display *dpy;
static InputPrefs prefs;
static GtkWidget *rate_scale, *delay_scale, *layout_combo, *login_button, *tap_switch, *speed_scale, *natural_switch;
static GtkWidget *pad_note;
static gboolean filling;
static guint save_timer;

/* The repeat rate slider: 0 is off, then keys a second, slow to fast (as the Mac's). */
static const int rates[] = {0, 2, 4, 7, 10, 15, 20, 25, 30, 40, 50};
/* The delay slider runs long to short, as the Mac's. */
static const int delays[] = {1500, 1000, 800, 660, 500, 400, 300, 250, 200};

static int nearest(const int *v, int n, int want)
{
	int best = 0;
	for (int i = 1; i < n; i++)
		if (abs(v[i] - want) < abs(v[best] - want))
			best = i;
	return best;
}

static gboolean save_now(gpointer u)
{
	(void)u;
	save_timer = 0;
	if (!input_prefs_save(&prefs))
		message("Your keyboard and trackpad settings couldn't be saved.", "~/.config/g4linux/input couldn't be written.");
	return G_SOURCE_REMOVE;
}

static void save_soon(void)
{
	if (save_timer)
		g_source_remove(save_timer);
	save_timer = g_timeout_add(300, save_now, NULL);
}

static void on_repeat(GtkRange *r, gpointer u)
{
	(void)r; (void)u;
	if (filling)
		return;
	int ri = (int)gtk_range_get_value(GTK_RANGE(rate_scale)), di = (int)gtk_range_get_value(GTK_RANGE(delay_scale));
	prefs.repeat = ri > 0;
	if (ri > 0)
		prefs.repeat_rate = rates[CLAMP(ri, 1, (int)G_N_ELEMENTS(rates) - 1)];
	prefs.repeat_delay = delays[CLAMP(di, 0, (int)G_N_ELEMENTS(delays) - 1)];
	prefs.set |= PREF_REPEAT;
	gtk_widget_set_sensitive(delay_scale, prefs.repeat);
	apply_keyboard_repeat(dpy, &prefs);
	XFlush(dpy);
	save_soon();
}

static void on_layout(GtkComboBox *c, gpointer u)
{
	(void)u;
	if (filling)
		return;
	const char *name = gtk_combo_box_get_active_id(c);
	if (!name)
		return;
	if (!apply_keyboard_layout(dpy, name)) {
		message("The keyboard layout couldn't be changed.", "X couldn't load it (its rules are in /usr/share/X11/xkb).");
		return;
	}
	g_strlcpy(prefs.layout, name, sizeof prefs.layout);
	prefs.set |= PREF_LAYOUT;
	save_soon();
}

static void on_login_done(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	gtk_widget_set_sensitive(login_button, TRUE);
	if (ok)
		gtk_button_set_label(GTK_BUTTON(login_button), "Used at the Login Screen");
	else if (error)
		message("The login screen's keyboard couldn't be changed.", error);
}

static void on_login_layout(GtkButton *b, gpointer u)
{
	(void)u;
	const char *name = gtk_combo_box_get_active_id(GTK_COMBO_BOX(layout_combo));
	if (!name)
		return;
	gtk_widget_set_sensitive(GTK_WIDGET(b), FALSE);
	const char *args[] = {"keyboard", name, NULL};
	run_helper(args, NULL, on_login_done, NULL);
}

static void on_pointer(void)
{
	if (filling)
		return;
	prefs.tap_to_click = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(tap_switch));
	prefs.tracking_speed = (int)gtk_range_get_value(GTK_RANGE(speed_scale));
	prefs.natural_scrolling = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(natural_switch));
	prefs.set |= PREF_TAP | PREF_SPEED | PREF_NATURAL;
	apply_pointers(dpy, &prefs, NULL);
	XFlush(dpy);
	save_soon();
}
static void on_switch(GObject *o, GParamSpec *ps, gpointer u) { (void)o; (void)ps; (void)u; on_pointer(); }
static void on_speed(GtkRange *r, gpointer u) { (void)r; (void)u; on_pointer(); }

void input_shown(void)
{
	filling = TRUE;
	/* What the file says, over what X says now (for anything it doesn't). */
	InputPrefs file;
	input_prefs_load(&file);
	prefs = (InputPrefs){.repeat = TRUE, .repeat_delay = 660, .repeat_rate = 25, .tap_to_click = TRUE};
	input_current(dpy, &prefs);
	prefs.set = file.set;
	if (file.set & PREF_LAYOUT)
		g_strlcpy(prefs.layout, file.layout, sizeof prefs.layout);

	gtk_range_set_value(GTK_RANGE(rate_scale), prefs.repeat ? MAX(nearest(rates, G_N_ELEMENTS(rates), prefs.repeat_rate), 1) : 0);
	gtk_range_set_value(GTK_RANGE(delay_scale), nearest(delays, G_N_ELEMENTS(delays), prefs.repeat_delay));
	gtk_widget_set_sensitive(delay_scale, prefs.repeat);

	/* The layout: the file's, or the one X has, if it's one of G4 Linux's. */
	const char *active = (file.set & PREF_LAYOUT) ? file.layout : NULL;
	g_autofree char *x = current_xkb_layout(dpy);
	for (int i = 0; !active && x && i < n_key_layouts; i++) {
		g_autofree char *k = key_layouts[i].xkb_variant
					     ? g_strdup_printf("%s(%s)", key_layouts[i].xkb_layout, key_layouts[i].xkb_variant)
					     : g_strdup(key_layouts[i].xkb_layout);
		if (!strcmp(k, x))
			active = key_layouts[i].name;
	}
	if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(layout_combo), active ? active : "nz-mac"))
		gtk_combo_box_set_active(GTK_COMBO_BOX(layout_combo), -1);

	PointerReport r;
	InputPrefs none = prefs;
	none.set = 0;               /* (only looking) */
	apply_pointers(dpy, &none, &r);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tap_switch), prefs.tap_to_click);
	gtk_range_set_value(GTK_RANGE(speed_scale), prefs.tracking_speed);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(natural_switch), prefs.natural_scrolling);
	gtk_widget_set_sensitive(tap_switch, r.touchpads > 0 || r.adb_trackpad);
	gtk_widget_set_sensitive(speed_scale, r.pointers > 0);
	gtk_widget_set_sensitive(natural_switch, r.pointers > 0);
	g_autofree char *say = r.touchpads ? g_strdup_printf("Trackpad: %s.", r.touchpad_name)
			       : r.adb_trackpad ? g_strdup_printf("Trackpad: built in.%s Tracking speed and scrolling apply to it "
								  "and to any mouse.", r.adb_no_taps_typing ? " Taps are ignored while you type." : "")
			       : r.pointers ? g_strdup("This Mac's trackpad taps by itself (it isn't one libinput can set); "
						       "tracking speed and scrolling apply to it and to any mouse.")
					    : g_strdup("No trackpad or mouse that G4 Linux can set was found. "
						       "These settings apply to one plugged in later.");
	gtk_label_set_text(GTK_LABEL(pad_note), say);
	filling = FALSE;
}

/* ---- Shortcuts ----
 *
 * ~/.config/g4linux/shortcuts: Launchpad's key (g4-shell's) and the overview's
 * (g4-compositor's), told with g4-shell --open shortcuts. See shell/shortcuts.h: the
 * choices here are the keys each G4's keyboard leaves free. F1-F7 and F12 are its own
 * (brightness, mute, volume, Num Lock, mirroring, eject); the aluminium 15- and 17-inch
 * PowerBooks light the keyboard with F8-F10, so there the overview is Control-Up and
 * Control-Down and Launchpad has no key unless one is chosen. The first choice of each
 * is the Mac's default. */

typedef struct { const char *label, *keys; } ScChoice;
static const ScChoice sc_launchpad[] = {{"F8", "F8"}, {"Option-Command-L", "Option+Command+l"}, {"None", "none"}, {NULL, NULL}};
static const ScChoice sc_launchpad_lit[] = {{"None", "none"}, {"Option-Command-L", "Option+Command+l"}, {NULL, NULL}};
static const ScChoice sc_mission[] = {{"F9 and Control-Up Arrow", "F9 Control+Up"}, {"Control-Up Arrow", "Control+Up"}, {"None", "none"}, {NULL, NULL}};
static const ScChoice sc_mission_lit[] = {{"Control-Up Arrow", "Control+Up"}, {"None", "none"}, {NULL, NULL}};
static const ScChoice sc_app[] = {{"F10 and Control-Down Arrow", "F10 Control+Down"}, {"Control-Down Arrow", "Control+Down"}, {"None", "none"}, {NULL, NULL}};
static const ScChoice sc_app_lit[] = {{"Control-Down Arrow", "Control+Down"}, {"None", "none"}, {NULL, NULL}};
static const ScChoice sc_desktop[] = {{"F11", "F11"}, {"None", "none"}, {NULL, NULL}};
static const ScChoice sc_look_up[] = {{"Control-Command-D", "Control+Command+d"}, {"None", "none"}, {NULL, NULL}};
/* (A drag, not a key: g4-compositor's, with the left button held over any window.) */
static const ScChoice sc_cube[] = {{"Control-Option-Drag", "Control+Option+drag"}, {"None", "none"}, {NULL, NULL}};

/* A lit keyboard (F8-F10 its light): PowerBook5,1-5,9. */
static gboolean keyboard_light(void)
{
	const char *m = g_getenv("G4_SHELL_MODEL");
	g_autofree char *f = sys_path("/proc/device-tree/model"), *model = NULL;
	if (!m && g_file_get_contents(f, &model, NULL, NULL))
		m = model;
	return m && g_str_has_prefix(m, "PowerBook5,");
}

static void on_shortcut(GtkComboBox *c, gpointer action)
{
	const char *keys = gtk_combo_box_get_active_id(c);
	if (filling || !keys)
		return;
	g_autofree char *f = config_path("shortcuts");
	g_autoptr(KvFile) kv = kv_load(f, "# Keyboard shortcuts, from System Settings > Keyboard (see g4-shell's shortcuts.h).\n");
	kv_set(kv, action, keys);
	kv_save(kv);
	shell_open("shortcuts");
}

/* A row: the choices, the file's chosen (or one it has that isn't among them). */
static void shortcut_row(GtkWidget *g, const char *label, const char *action, const ScChoice *choices)
{
	g_autofree char *f = config_path("shortcuts");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	const char *now = kv_get(kv, action);
	GtkWidget *c = gtk_combo_box_text_new();
	gboolean found = FALSE;
	for (const ScChoice *ch = choices; ch->label; ch++) {
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), ch->keys, ch->label);
		found |= now && !g_ascii_strcasecmp(now, ch->keys);
	}
	if (now && !found)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), now, now);
	if (!now || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), now))
		gtk_combo_box_set_active(GTK_COMBO_BOX(c), 0);
	g_signal_connect(c, "changed", G_CALLBACK(on_shortcut), (gpointer)action);
	group_row(g, label, c);
}

GtkWidget *input_build(void)
{
	dpy = GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
	GtkWidget *page = page_new();

	GtkWidget *g = group_new(page, "Keyboard");
	group_row(g, "Key repeat rate", slider_new(0, G_N_ELEMENTS(rates) - 1, 1, "Off", "Fast", &rate_scale));
	group_row(g, "Delay until repeat", slider_new(0, G_N_ELEMENTS(delays) - 1, 1, "Long", "Short", &delay_scale));
	for (guint i = 0; i < G_N_ELEMENTS(rates); i++)
		gtk_scale_add_mark(GTK_SCALE(rate_scale), i, GTK_POS_BOTTOM, NULL);
	for (guint i = 0; i < G_N_ELEMENTS(delays); i++)
		gtk_scale_add_mark(GTK_SCALE(delay_scale), i, GTK_POS_BOTTOM, NULL);
	g_signal_connect(rate_scale, "value-changed", G_CALLBACK(on_repeat), NULL);
	g_signal_connect(delay_scale, "value-changed", G_CALLBACK(on_repeat), NULL);
	GtkWidget *test = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(test), "Type here to try them");
	group_row(g, NULL, test);

	g = group_new(page, "Layout");
	layout_combo = gtk_combo_box_text_new();
	for (int i = 0; i < n_key_layouts; i++)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(layout_combo), key_layouts[i].name, key_layouts[i].label);
	g_signal_connect(layout_combo, "changed", G_CALLBACK(on_layout), NULL);
	group_row(g, "Keyboard layout", layout_combo);
	login_button = gtk_button_new_with_label("Use at the Login Screen Too…");
	g_signal_connect(login_button, "clicked", G_CALLBACK(on_login_layout), NULL);
	GtkWidget *lr = group_row(g, NULL, login_button);
	gtk_box_pack_start(GTK_BOX(lr), note_new("The login screen and the console use the Mac's own layout until you choose."),
			   TRUE, TRUE, 0);
	row_note(page, "New Zealand is the U.S. layout with macrons (ā ē ī ō ū) on the right Option key.");

	g = group_new(page, "Shortcuts");
	gboolean lit = keyboard_light();
	shortcut_row(g, "Launchpad", "launchpad", lit ? sc_launchpad_lit : sc_launchpad);
	shortcut_row(g, "Mission Control", "mission-control", lit ? sc_mission_lit : sc_mission);
	shortcut_row(g, "Application windows", "application-windows", lit ? sc_app_lit : sc_app);
	shortcut_row(g, "Show Desktop", "show-desktop", sc_desktop);
	shortcut_row(g, "Look Up in Dictionary", "look-up", sc_look_up);
	shortcut_row(g, "Turn the cube by hand", "cube-by-hand", sc_cube);
	row_note(page, lit ? "F1 to F7 and F12 are the keyboard's own (brightness, sound, Num Lock, mirroring, eject), "
			     "and F8 to F10 light the keyboard."
			   : "F1 to F7 and F12 are the keyboard's own: brightness, sound, Num Lock, mirroring and eject.");

	g = group_new(page, "Trackpad");
	tap_switch = switch_new(TRUE, G_CALLBACK(on_switch), NULL);
	group_row(g, "Tap to click", tap_switch);
	group_row(g, "Tracking speed", slider_new(-100, 100, 5, "Slow", "Fast", &speed_scale));
	gtk_scale_add_mark(GTK_SCALE(speed_scale), 0, GTK_POS_BOTTOM, NULL);
	g_signal_connect(speed_scale, "value-changed", G_CALLBACK(on_speed), NULL);
	natural_switch = switch_new(FALSE, G_CALLBACK(on_switch), NULL);
	GtkWidget *nr = group_row(g, "Natural scrolling", natural_switch);
	(void)nr;
	pad_note = row_note(page, "");
	row_note(page, "Natural scrolling: the page moves the way your fingers do, as on a touch screen.");
	input_shown();
	return page;
}
