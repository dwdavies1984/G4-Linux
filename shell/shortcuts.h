/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * shortcuts.h: the keyboard shortcuts (g4-shell). Included by g4-shell.c after capture.h.
 *
 * ~/.config/g4linux/shortcuts, which System Settings > Keyboard > Shortcuts writes; read
 * here for Launchpad's key, and by g4-compositor for the overview's, which it takes:
 *
 *   launchpad=F8
 *   look-up=Control+Command+d     (Look Up: g4-dictionary --look-up, the word chosen anywhere)
 *   lock-screen=Control+Command+q (as the Apple menu shows them)
 *   log-out=Shift+Command+q
 *   mission-control=F9 Control+Up
 *   application-windows=F10 Control+Down
 *   show-desktop=F11
 *   cube-by-hand=Control+Option+drag   (the cube turned by hand, over any window: g4-compositor)
 *
 * Each is keys with spaces between them, each key its modifiers (Control, Option, Command,
 * Shift) and an X key name joined by "+" (Option+Command+l), or "none"; cube-by-hand's is
 * modifiers and "drag", a drag with the left button (Control+Option+drag). One that isn't
 * there has this Mac's default, which goes by its keyboard:
 *
 *   - F1-F7 and F12 are never used. On the G4 laptops they're brightness, mute, volume,
 *     Num Lock, display mirroring and eject, and the PMU daemon (pbbuttonsd) acts on them
 *     whatever else X does with them: F4 for Launchpad also turned the sound down.
 *   - The 15- and 17-inch aluminium PowerBooks (PowerBook5,1-5,9, the ones with a lit
 *     keyboard) turn its light on and off with F8 and dim and brighten it with F9 and
 *     F10. There, Mission Control and an application's windows are Control-Up and
 *     Control-Down (the modern Mac's), Show Desktop is F11, and Launchpad has no key (as on
 *     the modern Mac, where Show Launchpad is unassigned).
 *   - On every other G4 (the 12-inch PowerBook, the iBooks, the Titanium PowerBooks, the
 *     Mac mini) F9, F10 and F11 are the overview (as on Panther and Tiger), Control-Up
 *     and Control-Down work too, and F8 is Launchpad.
 *   - Look Up is Control-Command-D everywhere (the Mac's).
 *
 * Asked to read them again (g4-shell --open shortcuts), g4-shell takes its keys again and
 * sets _G4_SHORTCUTS on the root window (the file's time), for g4-compositor to do the same.
 */

#define SC_MOST 4

typedef struct { KeySym sym; unsigned int mods; } Combo;

/* g4-shell's own: Launchpad, Look Up in the Dictionary, Lock Screen and Log Out. */
static void look_up(void) { run("exec g4-dictionary --look-up"); }
static void lock_screen(void) { run("exec g4-lock --now"); }
static void log_out(void) { on_logout(NULL, NULL); }

typedef struct {
	const char *action;
	void (*act)(void);
	Combo keys[SC_MOST];
	int n;
} Shortcut;

static Shortcut shortcuts[] = {
	{"launchpad", launchpad_toggle, {{0, 0}}, 0},
	{"look-up", look_up, {{0, 0}}, 0},
	{"lock-screen", lock_screen, {{0, 0}}, 0},
	{"log-out", log_out, {{0, 0}}, 0},
};

/* A lit keyboard, with F8-F10 for its light: the aluminium 15- and 17-inch PowerBooks. */
static gboolean keyboard_light(void)
{
	const char *m = g_getenv("G4_SHELL_MODEL");   /* (the tests: another G4's keyboard) */
	return g_str_has_prefix(m ? m : machine.id ? machine.id : "", "PowerBook5,");
}

/* This Mac's default for one of them. */
static const char *shortcut_default(const char *action)
{
	gboolean lit = keyboard_light();
	if (!strcmp(action, "cube-by-hand"))
		return "Control+Option+drag";   /* (a drag, not a key: Control alone on the desktop's empty space too) */
	if (!strcmp(action, "launchpad"))
		return lit ? "none" : "F8";
	if (!strcmp(action, "mission-control"))
		return lit ? "Control+Up" : "F9 Control+Up";
	if (!strcmp(action, "application-windows"))
		return lit ? "Control+Down" : "F10 Control+Down";
	if (!strcmp(action, "show-desktop"))
		return "F11";
	if (!strcmp(action, "look-up"))
		return "Control+Command+d";
	if (!strcmp(action, "lock-screen"))
		return "Control+Command+q";
	if (!strcmp(action, "log-out"))
		return "Shift+Command+q";
	return "none";
}

/* "Option+Command+l": its key (as the key's own, unshifted) and modifiers. */
static gboolean combo_parse(const char *text, Combo *c)
{
	g_auto(GStrv) parts = g_strsplit(text, "+", -1);
	guint n = g_strv_length(parts);
	if (!n || !*parts[n - 1])
		return FALSE;
	c->mods = 0;
	for (guint i = 0; i + 1 < n; i++) {
		if (!g_ascii_strcasecmp(parts[i], "Control"))
			c->mods |= ControlMask;
		else if (!g_ascii_strcasecmp(parts[i], "Option"))
			c->mods |= Mod1Mask;
		else if (!g_ascii_strcasecmp(parts[i], "Command"))
			c->mods |= Mod4Mask;
		else if (!g_ascii_strcasecmp(parts[i], "Shift"))
			c->mods |= ShiftMask;
		else
			return FALSE;
	}
	KeySym lower, upper;
	XConvertCase(XStringToKeysym(parts[n - 1]), &lower, &upper);
	c->sym = lower;
	return c->sym != NoSymbol;
}

/* An action's keys: the file's, or this Mac's default. */
static int shortcut_keys(const char *action, Combo *out, int most)
{
	g_autofree char *f = settings_file("shortcuts"), *text = NULL;
	g_file_get_contents(f, &text, NULL, NULL);
	g_autofree char *v = conf_get(text, action);
	g_auto(GStrv) keys = g_strsplit_set(v ? v : shortcut_default(action), " ,", -1);
	int n = 0;
	for (char **k = keys; *k && n < most; k++)
		if (**k && g_ascii_strcasecmp(*k, "none") && combo_parse(*k, &out[n]))
			n++;
	return n;
}

static void shortcuts_grab(void)
{
	for (guint a = 0; a < G_N_ELEMENTS(shortcuts); a++) {
		Shortcut *sc = &shortcuts[a];
		sc->n = shortcut_keys(sc->action, sc->keys, SC_MOST);
		for (int i = 0; i < sc->n; i++)
			grab_combo(sc->keys[i].sym, sc->keys[i].mods);
	}
}

/* Is it one of ours? Then what it does. */
static Shortcut *shortcut_for(KeySym sym, unsigned int mods)
{
	for (guint a = 0; a < G_N_ELEMENTS(shortcuts); a++)
		for (int i = 0; i < shortcuts[a].n; i++)
			if (shortcuts[a].keys[i].sym == sym && shortcuts[a].keys[i].mods == mods)
				return &shortcuts[a];
	return NULL;
}

/* (capture.h's desktop_key) one of ours? Done, if asked to. */
static gboolean shortcut_run(KeySym sym, unsigned int mods, gboolean run_it)
{
	Shortcut *sc = shortcut_for(sym, mods);
	if (sc && run_it)
		sc->act();
	return sc != NULL;
}

/* System Settings changed them: our keys let go and taken again (ours all, so one that
 * was also another of ours is ours again), and g4-compositor told. */
static void shortcuts_changed(void)
{
	unsigned int locks[] = {0, LockMask, numlock_mask, LockMask | numlock_mask};
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	for (guint a = 0; a < G_N_ELEMENTS(shortcuts); a++)
		for (int i = 0; i < shortcuts[a].n; i++) {
			KeyCode k = XKeysymToKeycode(dpy, shortcuts[a].keys[i].sym);
			for (int l = 0; k && l < 4; l++)
				XUngrabKey(dpy, k, shortcuts[a].keys[i].mods | locks[l], root);
		}
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	grab_desktop_keys();
	g_autofree char *f = settings_file("shortcuts");
	GStatBuf st;
	g_autofree char *when = g_strdup_printf("%ld", g_stat(f, &st) == 0 ? (long)st.st_mtime : 0L);
	XChangeProperty(dpy, root, atom("_G4_SHORTCUTS"), XA_STRING, 8, PropModeReplace, (const unsigned char *)when, strlen(when));
	XFlush(dpy);
}
