/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-settings: System Settings, G4 Linux's settings app (settings.h says what's where).
 *
 * One window, as Mac OS X's settings have it: a toolbar with back and forward, a
 * button to show all the panes and a search field (the pane's name is the window's
 * title, in the title bar the toolbar continues); under it either
 * every pane, as a grid of pictures in bands (your account at the top, then the
 * personal settings, then the computer's), or the pane chosen, opened in place. The
 * window takes each pane's height. Panes are made the first time they're opened, so
 * starting System Settings on a G4 costs only the grid. A second g4-settings brings
 * the first one's window forward (at the pane it names) and exits. */
#define _GNU_SOURCE
#include "settings.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"

#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

GtkWidget *settings_window;

/* Bands: 0, the personal settings; 1, the computer's. */
static Pane panes[] = {
	{"general", "General", "preferences-desktop-appearance-symbolic", .50, .51, .56,
	 "appearance light dark auto night accent colour color highlight theme", FALSE, general_build, general_shown, NULL,
	 NULL, NULL},
	{"desktop", "Desktop & Dock", "preferences-desktop-wallpaper-symbolic", .22, .62, .96,
	 "wallpaper background picture dock icons magnification style glass shade effects shadows genie cube wobbly compositor",
	 FALSE, desktop_build, desktop_shown, NULL, NULL, NULL},
	{"lock", "Lock Screen", "system-lock-screen-symbolic", .26, .27, .32, "screen saver password lock lid", FALSE,
	 lock_build, lock_shown, lock_hidden, NULL, NULL},
	{"users", "Users & Login", "avatar-default-symbolic", .36, .52, .96, "account picture name password automatic login",
	 FALSE, users_build, users_shown, NULL, NULL, NULL},
	{"update", "Software Update", "software-update-available-symbolic", .50, .51, .56,
	 "version release update upgrade about", TRUE, update_build, update_shown, NULL, NULL, NULL},
	{"wifi", "Wi-Fi", "network-wireless-symbolic", .08, .48, .96, "network internet wireless airport join", TRUE,
	 wifi_build, wifi_shown, NULL, wifi_activated, NULL},
	{"bluetooth", "Bluetooth", "bluetooth-active-symbolic", .10, .45, .93,
	 "wireless headphones headset speaker mouse keyboard trackpad pair devices", TRUE, bluetooth_build, bluetooth_shown,
	 bluetooth_hidden, NULL, NULL},
	{"sound", "Sound", "audio-volume-high-symbolic", .96, .26, .36, "volume mute speakers headphones output alert beep",
	 TRUE, sound_build, sound_shown, sound_hidden, NULL, NULL},
	{"keyboard", "Keyboard & Trackpad", "input-keyboard-symbolic", .52, .53, .58,
	 "layout key repeat delay trackpad touchpad tap click tracking speed scrolling natural mouse", TRUE, input_build,
	 input_shown, NULL, NULL, NULL},
	{"printers", "Printers & Scanners", "printer-symbolic", .40, .42, .48,
	 "printer print printing scanner airprint ipp queue paper a4 letter default cups", TRUE, printers_build,
	 printers_shown, printers_hidden, NULL, NULL},
	{"displays", "Displays", "video-display-symbolic", .16, .56, .96,
	 "screen resolution monitor external projector mirror arrange brightness night tint refresh", TRUE, displays_build,
	 displays_shown, displays_hidden, NULL, NULL},
	{"energy", "Energy Saver", "battery-level-80-symbolic", .20, .74, .30,
	 "battery power adapter processor speed display sleep performance", TRUE, energy_build, energy_shown, energy_hidden,
	 NULL, NULL},
	{"datetime", "Date & Time", "preferences-system-time-symbolic", .62, .42, .92,
	 "clock time zone 24-hour network time chrony date", TRUE, datetime_build, datetime_shown, datetime_hidden, NULL, NULL},
};
#define N_PANES G_N_ELEMENTS(panes)

static GtkWidget *stack, *home, *back_button, *forward_button, *search, *account_name_label, *face_area;
static GtkWidget *tiles[N_PANES];
static Pane *current;               /* NULL: Show All */
static GPtrArray *history;          /* Pane * (NULL for Show All), for back and forward */
static guint here;                  /* where in it */

#define WINDOW_W 668
#define COLUMNS 8                   /* Show All's pictures to a row */
#define TILE 40                     /* ...their size, and their symbols' */
#define TILE_GLYPH 24
#define MAX_H 640                   /* a pane's height, at most (fit_window keeps it on the screen) */

/* ---- Pictures: the pane's symbol, white, on a rounded square of its colour ---- */

/* Each kept, once made, in ~/.cache/g4linux/settings-tiles, by what it is made of (the
 * symbol's file and its time, the size and colour): the symbols are SVGs, and drawing
 * the window's eleven took a G4 some 150 ms at each start. */
static char *tile_cache(Pane *p, int size, int glyph, GtkIconInfo *info)
{
	const char *file = info ? gtk_icon_info_get_filename(info) : NULL;
	GStatBuf st;
	if (!file || g_stat(file, &st) != 0)
		return NULL;
	g_autofree char *key = g_strdup_printf("%s|%ld|%d|%d|%.3f,%.3f,%.3f", file, (long)st.st_mtime, size, glyph, p->r, p->g, p->b);
	g_autofree char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, key, -1);
	g_autofree char *name = g_strconcat(sum, ".png", NULL);
	return g_build_filename(g_get_user_cache_dir(), "g4linux", "settings-tiles", name, NULL);
}

static cairo_surface_t *tile(Pane *p, int size, int glyph)
{
	GtkIconInfo *info = gtk_icon_theme_lookup_icon(gtk_icon_theme_get_default(), p->icon, glyph, GTK_ICON_LOOKUP_FORCE_SIZE);
	g_autofree char *kept = tile_cache(p, size, glyph, info);
	if (kept) {
		cairo_surface_t *c = cairo_image_surface_create_from_png(kept);
		if (cairo_surface_status(c) == CAIRO_STATUS_SUCCESS && cairo_image_surface_get_width(c) == size) {
			g_clear_object(&info);
			return c;
		}
		cairo_surface_destroy(c);
	}
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size + 2);
	cairo_t *cr = cairo_create(s);
	double r = size * .23;
	for (int pass = 0; pass < 2; pass++) {
		/* A soft shadow under it, then the square. */
		double y0 = pass ? 0 : 1.5;
		cairo_new_sub_path(cr);
		cairo_arc(cr, size - r, y0 + r, r, -G_PI / 2, 0);
		cairo_arc(cr, size - r, y0 + size - r, r, 0, G_PI / 2);
		cairo_arc(cr, r, y0 + size - r, r, G_PI / 2, G_PI);
		cairo_arc(cr, r, y0 + r, r, G_PI, 3 * G_PI / 2);
		cairo_close_path(cr);
		if (!pass) {
			cairo_set_source_rgba(cr, 0, 0, 0, .18);
			cairo_fill(cr);
			continue;
		}
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, size);
		cairo_pattern_add_color_stop_rgb(g, 0, MIN(1, p->r + .14), MIN(1, p->g + .14), MIN(1, p->b + .14));
		cairo_pattern_add_color_stop_rgb(g, 1, p->r * .86, p->g * .86, p->b * .86);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
	}
	if (info) {
		GdkRGBA white = {1, 1, 1, 1};
		GdkPixbuf *pb = gtk_icon_info_load_symbolic(info, &white, NULL, NULL, NULL, NULL, NULL);
		if (pb) {
			gdk_cairo_set_source_pixbuf(cr, pb, (size - gdk_pixbuf_get_width(pb)) / 2.0, (size - gdk_pixbuf_get_height(pb)) / 2.0);
			cairo_paint(cr);
			g_object_unref(pb);
		}
		g_object_unref(info);
	}
	cairo_destroy(cr);
	if (kept) {
		g_autofree char *dir = g_path_get_dirname(kept);
		g_mkdir_with_parents(dir, 0700);
		g_autofree char *tmp = g_strconcat(kept, ".new", NULL);
		if (cairo_surface_write_to_png(s, tmp) == CAIRO_STATUS_SUCCESS)
			g_rename(tmp, kept);
	}
	return s;
}

static GtkWidget *tile_image(Pane *p, int size, int glyph)
{
	cairo_surface_t *s = tile(p, size, glyph);
	GtkWidget *img = gtk_image_new_from_surface(s);
	cairo_surface_destroy(s);
	return img;
}

/* ---- The footer: the lock, where a pane has settings for the whole Mac, and help ---- */

/* Each pane's help: what it does, plainly; and the guide's section, where it has one
 * (docs/USING.md, online). A pane missing here has no "?". */
#define GUIDE "https://github.com/dwdavies1984/G4-Linux/blob/main/docs/USING.md#"
static const struct {
	const char *id, *text, *guide;
} help[] = {
	{"general", "Appearance makes every window Light or Dark; Auto is Light by day and Dark from sunset to sunrise.\n\n"
		    "The accent colour is for buttons, selections, switches and sliders. The highlight colour is behind words you "
		    "select.\n\nPrograms change as soon as you choose, while g4-settingsd runs (it starts with the desktop).", NULL},
	{"desktop", "Wallpaper: G4 Linux's own pictures, and yours in Pictures \xe2\x80\xba Wallpapers. Choose a Picture\xe2\x80\xa6 takes "
		    "one from anywhere.\n\nDock: Classic or Modern, how dark its glass is, its size, and magnification under the "
		    "pointer.\n\nMenu Bar: the processor and its temperature, and the Programs menu. Hot Corners: what happens "
		    "when the pointer reaches a corner of the screen. Desktop Effects: windows that fade, shrink into the Dock and "
		    "turn on a cube, where the graphics chip can draw them.", "the-desktop"},
	{"lock", "Screen Saver: which one, and how soon it starts. On battery the screen just goes black, unless you choose "
		 "to show the screen saver there too.\n\nLock: how soon the password is asked for once the screen saver has "
		 "started or the display has turned off, and whether closing the lid locks the screen. Lock Screen Now locks "
		 "it at once.", NULL},
	{"users", "Your picture, as the login window and the menu bar show it, and your full name.\n\nChange Password\xe2\x80\xa6 "
		  "changes your login password. Passwords goes on opening your saved passwords with the new one.\n\nLog in "
		  "automatically: this Mac starts straight to your desktop, without the login window. Changing it needs an "
		  "administrator's password.", NULL},
	{"update", "Whether this Mac has the newest release of G4 Linux, and what's in it. Update Now installs only what "
		   "changed, signed with G4 Linux's release key, and offers to restart when a new kernel arrives.\n\n"
		   "Automatically keep my Mac up to date: updates install by themselves. Changing it needs an administrator's "
		   "password.", "software-update"},
	{"wifi", "Wi-Fi Settings\xe2\x80\xa6 opens the menu bar's Wi-Fi window: Wi-Fi on or off, the networks this Mac has joined, "
		 "and joining a hidden network.\n\nThe passwords of the networks it has joined show in Passwords.", "wi-fi"},
	{"sound", "Output: where sound plays, the Mac's own speakers and headphones, or sound plugged in through USB. If the "
		  "one chosen is unplugged, sound comes from the Mac's own.\n\nVolume: the output volume and mute, as the "
		  "volume keys set them. Alerts: how loud the alert sound is.", NULL},
	{"keyboard", "Keyboard: how fast a held key repeats, and how soon it starts.\n\nLayout: your keyboard's layout. Use at "
		     "the Login Screen Too\xe2\x80\xa6 sets it for the login screen and the console as well, with an "
		     "administrator's password.\n\nShortcuts: the keys for the desktop's overviews. Trackpad: tap to click, "
		     "tracking speed, and natural scrolling (the page moves the way your fingers do).", "the-trackpad-and-keyboard"},
	{"displays", "Resolution and refresh rate, for each screen. Detect Displays finds one just plugged in.\n\nWith two "
		     "displays, Arrangement shows where they sit: drag one to match, or mirror them. The white bar marks the main "
		     "display, with the menu bar and the Dock.\n\nBrightness, for the built-in display. Night Tint: warmer "
		     "colours after dark, always or between set hours.", NULL},
	{"energy", "How fast the processor and graphics run, on the power adapter and on battery: Highest, Automatic (fast "
		   "when busy, cool and quiet when not) or Reduced (the battery lasts longest).\n\nDisplay: when the display "
		   "turns off, and how soon the password is asked for after it does. Menu Bar: the battery's status, and its "
		   "percentage.", "sleep"},
	{"datetime", "Set the date and time automatically, from time servers on the internet (chrony), or by hand with "
		     "Set\xe2\x80\xa6.\n\nClock: how the menu bar shows the date and time. Time Zone: your region and the closest "
		     "city.\n\nChanging the date, time or time zone needs an administrator's password: click the lock to give it "
		     "once for the pane.", NULL},
};

/* The panes with settings for the whole Mac, and the one polkit action that covers them (the policy keeps a
 * password given for a few minutes: auth_admin_keep) */
static const struct {
	const char *id, *action;
} admin[] = {
	{"datetime", "org.g4linux.settings.date-time"}, {"users", "org.g4linux.settings.autologin"},
	{"update", "org.g4linux.settings.auto-update"}, {"keyboard", "org.g4linux.settings.keyboard"},
};

static GtkWidget *footer, *lock_button, *lock_label, *help_button;
static gboolean unlocked;
static guint lock_serial;   /* (a check's answer for a pane no longer shown is dropped) */

static const char *pane_action(Pane *p)
{
	for (guint i = 0; p && i < G_N_ELEMENTS(admin); i++)
		if (!strcmp(admin[i].id, p->id))
			return admin[i].action;
	return NULL;
}

static int pane_help(Pane *p)
{
	for (guint i = 0; p && i < G_N_ELEMENTS(help); i++)
		if (!strcmp(help[i].id, p->id))
			return (int)i;
	return -1;
}

static void lock_show(void)
{
	GtkImage *img = GTK_IMAGE(gtk_button_get_image(GTK_BUTTON(lock_button)));
	gtk_image_set_from_icon_name(img, unlocked ? "changes-allow-symbolic" : "changes-prevent-symbolic", GTK_ICON_SIZE_BUTTON);
	gtk_image_set_pixel_size(img, 20);   /* (the 16-pixel glyphs, open and shut, drawn larger) */
	gtk_label_set_text(GTK_LABEL(lock_label), unlocked ? "Click the lock to prevent further changes." : "Click the lock to make changes.");
	gtk_widget_set_tooltip_text(lock_button, unlocked ? "Lock" : "Unlock: an administrator's password");
}

/* This process, as polkit names a subject: pid, start time, uid (so that a recycled pid can't pass) */
static char *self_subject(void)
{
	g_autofree char *stat = NULL;
	unsigned long long start = 0;
	if (g_file_get_contents("/proc/self/stat", &stat, NULL, NULL)) {
		const char *p = strrchr(stat, ')');
		for (int field = 2; p && *p && field < 22; p++)
			if (*p == ' ')
				field++;
		if (p)
			start = strtoull(p, NULL, 10);
	}
	return g_strdup_printf("%d,%llu,%u", (int)getpid(), start, (unsigned)getuid());
}

static void on_pkcheck(GObject *o, GAsyncResult *res, gpointer serial)
{
	GSubprocess *p = G_SUBPROCESS(o);
	gboolean ok = g_subprocess_wait_finish(p, res, NULL) && g_subprocess_get_if_exited(p) && !g_subprocess_get_exit_status(p);
	if (GPOINTER_TO_UINT(serial) != lock_serial || !footer)
		return;
	unlocked = ok;
	lock_show();
}

/* Whether polkit would let this pane's changes through without asking (interactive: ask now, as the lock's click
 * does). pkcheck, as pkexec asks: about this process, which pkexec names as its subject. */
static void lock_check(gboolean interactive)
{
	const char *action = pane_action(current);
	lock_serial++;
	if (!action)
		return;
	g_autofree char *subject = self_subject();
	const char *argv[] = {"pkcheck", "--action-id", action, "--process", subject, interactive ? "--allow-user-interaction" : NULL, NULL};
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	if (!p) {
		unlocked = FALSE;
		lock_show();
		return;
	}
	g_subprocess_wait_async(p, NULL, on_pkcheck, GUINT_TO_POINTER(lock_serial));
	g_object_unref(p);
}

void settings_lock_refresh(void)
{
	if (footer && pane_action(current))
		lock_check(FALSE);
}

static void on_revoked(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_subprocess_wait_finish(G_SUBPROCESS(o), res, NULL);
	settings_lock_refresh();
}

static void on_lock(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (!unlocked) {
		lock_check(TRUE);
		return;
	}
	/* Locked again: the passwords polkit keeps for this session, given up */
	const char *argv[] = {"pkcheck", "--revoke-temp", NULL};
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	unlocked = FALSE;
	lock_show();
	if (p) {
		g_subprocess_wait_async(p, NULL, on_revoked, NULL);
		g_object_unref(p);
	}
}

static void free_url(gpointer url, GClosure *c)
{
	(void)c;
	g_free(url);
}

static void on_guide(GtkButton *b, gpointer url)
{
	gtk_show_uri_on_window(GTK_WINDOW(settings_window), url, GDK_CURRENT_TIME, NULL);
	gtk_widget_hide(gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER));
}

/* "?": the pane's help, in a popover beside it */
static void on_help(GtkButton *b, gpointer u)
{
	(void)u;
	int i = pane_help(current);
	if (i < 0)
		return;
	GtkWidget *pop = gtk_popover_new(GTK_WIDGET(b));
	gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_TOP);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	g_object_set(box, "margin", 6, NULL);
	GtkWidget *t = gtk_label_new(current->title);
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(t), "g4s-heading");
	gtk_box_pack_start(GTK_BOX(box), t, FALSE, FALSE, 0);
	GtkWidget *l = gtk_label_new(help[i].text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 46);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "g4s-help");
	gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
	if (help[i].guide) {
		GtkWidget *g = gtk_button_new_with_label("More in the G4 Linux guide");
		gtk_style_context_add_class(gtk_widget_get_style_context(g), "link");
		gtk_style_context_add_class(gtk_widget_get_style_context(g), "g4s-help-link");
		gtk_widget_set_halign(g, GTK_ALIGN_START);
		g_signal_connect_data(g, "clicked", G_CALLBACK(on_guide), g_strconcat(GUIDE, help[i].guide, NULL), free_url, 0);
		gtk_box_pack_start(GTK_BOX(box), g, FALSE, FALSE, 0);
	}
	gtk_container_add(GTK_CONTAINER(pop), box);
	g_signal_connect(pop, "closed", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_widget_show_all(pop);
	gtk_popover_popup(GTK_POPOVER(pop));
}

/* The footer, as the pane shown needs it: none for Show All */
static void footer_update(void)
{
	gboolean lock = pane_action(current) != NULL, h = pane_help(current) >= 0;
	gtk_widget_set_visible(footer, current && (lock || h));
	gtk_widget_set_visible(lock_button, lock);
	gtk_widget_set_visible(lock_label, lock);
	gtk_widget_set_visible(help_button, h);
	unlocked = FALSE;
	if (lock) {
		lock_show();
		lock_check(FALSE);
	}
}

static GtkWidget *make_footer(void)
{
	footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(footer), "g4s-footer");
	lock_button = gtk_button_new_from_icon_name("changes-prevent-symbolic", GTK_ICON_SIZE_LARGE_TOOLBAR);
	gtk_button_set_relief(GTK_BUTTON(lock_button), GTK_RELIEF_NONE);
	gtk_style_context_add_class(gtk_widget_get_style_context(lock_button), "g4s-lock");
	gtk_widget_set_can_focus(lock_button, FALSE);
	g_signal_connect(lock_button, "clicked", G_CALLBACK(on_lock), NULL);
	gtk_box_pack_start(GTK_BOX(footer), lock_button, FALSE, FALSE, 0);
	lock_label = gtk_label_new("");
	gtk_style_context_add_class(gtk_widget_get_style_context(lock_label), "g4s-lock-words");
	gtk_box_pack_start(GTK_BOX(footer), lock_label, FALSE, FALSE, 0);
	help_button = gtk_button_new_with_label("?");
	gtk_style_context_add_class(gtk_widget_get_style_context(help_button), "g4s-help-button");
	gtk_widget_set_tooltip_text(help_button, "Help");
	gtk_widget_set_can_focus(help_button, FALSE);
	gtk_widget_set_valign(help_button, GTK_ALIGN_CENTER);
	g_signal_connect(help_button, "clicked", G_CALLBACK(on_help), NULL);
	gtk_box_pack_end(GTK_BOX(footer), help_button, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(lock_button, TRUE);
	gtk_widget_set_no_show_all(lock_label, TRUE);
	gtk_widget_set_no_show_all(help_button, TRUE);
	gtk_widget_set_no_show_all(footer, TRUE);
	return footer;
}

/* ---- Going from pane to pane ---- */

static Pane *pane_named(const char *id)
{
	for (guint i = 0; id && i < N_PANES; i++)
		if (!strcmp(panes[i].id, id))
			return &panes[i];
	/* The Mac's names for them, and a few more people may type. */
	static const char *also[][2] = {{"dock", "desktop"}, {"wallpaper", "desktop"},
					{"display", "displays"}, {"keyboard-trackpad", "keyboard"}, {"trackpad", "keyboard"},
					{"mouse", "keyboard"}, {"power", "energy"}, {"battery", "energy"},
					{"screensaver", "lock"}, {"accounts", "users"}, {"login", "users"},
					{"network", "wifi"}, {"bt", "bluetooth"}, {"time", "datetime"}, {"date", "datetime"},
					{"about", "update"}, {"software-update", "update"}};
	for (guint i = 0; id && i < G_N_ELEMENTS(also); i++)
		if (!strcmp(also[i][0], id))
			return pane_named(also[i][1]);
	return NULL;
}

/* The pane's page, scrolled if it's taller than the screen has room for. */
static GtkWidget *make_page(Pane *p)
{
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), MAX_H);
	gtk_style_context_add_class(gtk_widget_get_style_context(scroll), "g4s-content");
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_set(col, "margin-start", 24, "margin-end", 24, "margin-top", 6, "margin-bottom", 20, NULL);
	gtk_box_pack_start(GTK_BOX(col), page_finish(p->build()), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(scroll), col);
	gtk_widget_show_all(scroll);
	return scroll;
}

/* The window the height of what it shows, as the Mac's settings window does: within
 * the screen's room between the menu bar and the Dock, and moved up if its bottom would
 * go past it. */
static void fit_window(void)
{
	GtkWidget *child = gtk_stack_get_visible_child(GTK_STACK(stack));
	if (!child)
		return;
	/* (Before it is shown, on the screen it will open on: so that it opens at its size
	 * at once, rather than opening at another, then laid out and drawn again.) */
	GdkWindow *gw = gtk_widget_get_window(settings_window);
	GdkDisplay *dpy = gdk_display_get_default();
	GdkMonitor *mon = gw ? gdk_display_get_monitor_at_window(gdk_window_get_display(gw), gw) : gdk_display_get_primary_monitor(dpy);
	if (!mon)
		mon = gdk_display_get_monitor(dpy, 0);
	GdkRectangle area = {0, 0, 1024, 768};
	if (mon)
		gdk_monitor_get_workarea(mon, &area);
	int min, nat, tmin, tnat;
	gtk_widget_get_preferred_height_for_width(child, WINDOW_W, &min, &nat);
	/* (A pane's own column, margins and all: the scrolled window asks a little less of it than
	 * it takes, so a pane that fits would scroll.) */
	if (GTK_IS_SCROLLED_WINDOW(child)) {
		GtkWidget *view = gtk_bin_get_child(GTK_BIN(child));
		GtkWidget *col = GTK_IS_BIN(view) ? gtk_bin_get_child(GTK_BIN(view)) : NULL;
		int cmin, cnat;
		if (col) {
			gtk_widget_get_preferred_height_for_width(col, WINDOW_W, &cmin, &cnat);
			nat = MAX(nat, cnat);
		}
	}
	GtkWidget *bar = g_object_get_data(G_OBJECT(settings_window), "toolbar");
	gtk_widget_get_preferred_height_for_width(bar, WINDOW_W, &tmin, &tnat);
	if (footer && gtk_widget_get_visible(footer)) {   /* (the lock and "?" under the pane) */
		int fmin, fnat;
		gtk_widget_get_preferred_height_for_width(footer, WINDOW_W, &fmin, &fnat);
		tnat += fnat;
	}
	int room = area.height - 34 - tnat;        /* (34: the window's title bar, and a little air) */
	int h = tnat + MIN(MAX(nat, 200) + 6, room);     /* (+6: no scroll bar for a pane that fits) */
	gtk_window_resize(GTK_WINDOW(settings_window), WINDOW_W, h);
	if (!gtk_widget_get_mapped(settings_window))
		return;                 /* (where it goes: GTK_WIN_POS_CENTER, as it is shown) */
	int x, y;
	gtk_window_get_position(GTK_WINDOW(settings_window), &x, &y);
	if (y + h + 30 > area.y + area.height)
		gtk_window_move(GTK_WINDOW(settings_window), x, MAX(area.y, area.y + area.height - h - 30));
}

/* A pane grew or shrank (a row shown or hidden): the window again, once it's laid out. */
static guint fit_idle;
static gboolean fit_later(gpointer u)
{
	(void)u;
	fit_idle = 0;
	if (settings_window)
		fit_window();
	return G_SOURCE_REMOVE;
}

void settings_fit(void)
{
	if (!fit_idle)
		fit_idle = g_idle_add(fit_later, NULL);
}

static void update_toolbar(void)
{
	const char *title = current ? current->title : "System Settings";
	gtk_window_set_title(GTK_WINDOW(settings_window), title);
	gtk_widget_set_sensitive(back_button, here > 0);
	gtk_widget_set_sensitive(forward_button, here + 1 < history->len);
	GApplication *app = g_application_get_default();   /* (View's Back and Forward, as the buttons) */
	GAction *a;
	if (app && (a = g_action_map_lookup_action(G_ACTION_MAP(app), "back")))
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), here > 0);
	if (app && (a = g_action_map_lookup_action(G_ACTION_MAP(app), "forward")))
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), here + 1 < history->len);
}

/* Show p (NULL: every pane); record: a step of its own, for Back to return from. */
static void go(Pane *p, gboolean record)
{
	if (record && (history->len == 0 || g_ptr_array_index(history, here) != p)) {
		if (history->len)
			g_ptr_array_set_size(history, here + 1);
		g_ptr_array_add(history, p);
		here = history->len - 1;
	}
	if (p != current) {
		if (current && current->hidden)
			current->hidden();
		current = p;
		if (p && !p->page) {
			/* The first time: made now (a G4 takes a moment, so the pointer says so). */
			GdkWindow *w = gtk_widget_get_window(settings_window);
			GdkCursor *busy = w ? gdk_cursor_new_from_name(gdk_window_get_display(w), "wait") : NULL;
			if (busy) {
				gdk_window_set_cursor(w, busy);
				gdk_display_flush(gdk_window_get_display(w));
			}
			p->page = make_page(p);
			gtk_stack_add_named(GTK_STACK(stack), p->page, p->id);
			if (busy) {
				gdk_window_set_cursor(w, NULL);
				g_object_unref(busy);
			}
		} else if (p && p->shown) {
			p->shown();
		} else if (!p) {
			account_refresh();
			gtk_label_set_text(GTK_LABEL(account_name_label), account_name());
			gtk_widget_queue_draw(face_area);
		}
		gtk_stack_set_visible_child(GTK_STACK(stack), p ? p->page : home);
		footer_update();
		if (p) {
			GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(p->page));
			gtk_adjustment_set_value(adj, 0);
		}
	}
	update_toolbar();
	fit_window();
}

static void on_back(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (here > 0) {
		here--;
		go(g_ptr_array_index(history, here), FALSE);
	}
}

static void on_forward(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	if (here + 1 < history->len) {
		here++;
		go(g_ptr_array_index(history, here), FALSE);
	}
}

static void on_show_all(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	go(NULL, TRUE);
}

/* A pane chosen from the grid: opened, and told it was chosen (Wi-Fi opens the menu
 * bar's Wi-Fi window). */
static void open_pane(Pane *p)
{
	go(p, TRUE);
	if (p->activated)
		p->activated();
}

static void on_tile(GtkButton *b, gpointer u)
{
	(void)b;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	open_pane(u);
}

static gboolean on_account(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (e->button == 1)
		open_pane(pane_named("users"));
	return TRUE;
}

void settings_show_pane(const char *id)
{
	Pane *p = pane_named(id);
	if (p)
		open_pane(p);
}

/* ---- Search: the panes whose names or keywords match stay bright; the rest dim ---- */

static gboolean matches(Pane *p, const char *text)
{
	g_autofree char *hay = g_utf8_strdown(p->title, -1), *more = g_utf8_strdown(p->keywords, -1);
	g_autofree char *needle = g_utf8_strdown(text, -1);
	g_auto(GStrv) words = g_strsplit_set(needle, " ", -1);
	for (char **w = words; *w; w++)
		if (**w && !strstr(hay, *w) && !strstr(more, *w))
			return FALSE;
	return TRUE;
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)u;
	const char *text = gtk_entry_get_text(GTK_ENTRY(e));
	if (*text && current)
		go(NULL, TRUE);
	for (guint i = 0; i < N_PANES; i++) {
		GtkStyleContext *s = gtk_widget_get_style_context(tiles[i]);
		if (!*text || matches(&panes[i], text))
			gtk_style_context_remove_class(s, "g4s-dim");
		else
			gtk_style_context_add_class(s, "g4s-dim");
	}
}

/* Return in the search field: the first pane it found. */
static void on_search_activate(GtkEntry *e, gpointer u)
{
	(void)u;
	const char *text = gtk_entry_get_text(e);
	for (guint i = 0; *text && i < N_PANES; i++)
		if (matches(&panes[i], text)) {
			gtk_entry_set_text(e, "");
			open_pane(&panes[i]);
			return;
		}
}

/* ---- Show All: the account, then the panes in their bands ---- */

static gboolean on_face_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	account_face_draw(w, cr, 30);
	return FALSE;
}

static GtkWidget *make_home(void)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "g4s-home");

	/* The account: its picture and name, which open Users & Login. */
	GtkWidget *who = gtk_event_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(who), "g4s-band");
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	g_object_set(row, "margin-start", 26, "margin-end", 26, "margin-top", 14, "margin-bottom", 14, NULL);
	face_area = gtk_drawing_area_new();
	gtk_widget_set_size_request(face_area, 66, 66);
	g_signal_connect(face_area, "draw", G_CALLBACK(on_face_draw), NULL);
	gtk_box_pack_start(GTK_BOX(row), face_area, FALSE, FALSE, 0);
	GtkWidget *names = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_valign(names, GTK_ALIGN_CENTER);
	account_name_label = gtk_label_new(account_name());
	gtk_label_set_xalign(GTK_LABEL(account_name_label), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(account_name_label), "g4s-account");
	GtkWidget *sub = gtk_label_new("Your picture, name, password and login");
	gtk_label_set_xalign(GTK_LABEL(sub), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(sub), "g4s-account-sub");
	gtk_box_pack_start(GTK_BOX(names), account_name_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(names), sub, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), names, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(who), row);
	gtk_widget_add_events(who, GDK_BUTTON_PRESS_MASK);
	g_signal_connect(who, "button-press-event", G_CALLBACK(on_account), NULL);
	gtk_box_pack_start(GTK_BOX(box), who, FALSE, FALSE, 0);

	for (int band = 0; band < 2; band++) {
		gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
		GtkWidget *grid = gtk_grid_new();
		gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
		gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
		g_object_set(grid, "margin-start", 6, "margin-end", 6, "margin-top", 14, "margin-bottom", 14, NULL);
		GtkWidget *bg = gtk_event_box_new();
		gtk_style_context_add_class(gtk_widget_get_style_context(bg), band ? "g4s-band" : "g4s-band-alt");
		gtk_container_add(GTK_CONTAINER(bg), grid);
		int n = 0;
		for (guint i = 0; i < N_PANES; i++) {
			Pane *p = &panes[i];
			if (p->section != (band == 1))
				continue;
			GtkWidget *b = gtk_button_new(), *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
			gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
			gtk_style_context_add_class(gtk_widget_get_style_context(b), "g4s-tile");
			gtk_box_pack_start(GTK_BOX(col), tile_image(p, TILE, TILE_GLYPH), FALSE, FALSE, 0);
			GtkWidget *l = gtk_label_new(p->title);
			gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
			gtk_label_set_justify(GTK_LABEL(l), GTK_JUSTIFY_CENTER);
			gtk_label_set_max_width_chars(GTK_LABEL(l), 10);
			gtk_label_set_lines(GTK_LABEL(l), 2);
			gtk_box_pack_start(GTK_BOX(col), l, FALSE, FALSE, 0);
			gtk_container_add(GTK_CONTAINER(b), col);
			gtk_widget_set_tooltip_text(b, p->title);
			g_signal_connect(b, "clicked", G_CALLBACK(on_tile), p);
			gtk_widget_set_valign(b, GTK_ALIGN_START);
			gtk_grid_attach(GTK_GRID(grid), b, n % COLUMNS, n / COLUMNS, 1, 1);
			tiles[i] = b;
			n++;
		}
		/* (Empty places keep the columns the same width in both bands.) */
		for (; n < COLUMNS; n++)
			gtk_grid_attach(GTK_GRID(grid), gtk_label_new(""), n, 0, 1, 1);
		gtk_box_pack_start(GTK_BOX(box), bg, FALSE, FALSE, 0);
	}
	return box;
}

/* ---- The window ---- */

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)u;
	if (!(e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_MOD1_MASK))) {
		/* Typing with nothing else taking it searches, as on the Mac (the field isn't given
		 * the focus at the start, so that it shows "Search"). */
		gunichar c = gdk_keyval_to_unicode(e->keyval);
		if (!gtk_window_get_focus(GTK_WINDOW(w)) && c && g_unichar_isprint(c))
			gtk_widget_grab_focus(search);
		return FALSE;
	}
	switch (e->keyval) {
	case GDK_KEY_w:
	case GDK_KEY_q:
		/* Command-W and Command-Q close it (the Mac's keys; Ctrl on a PC keyboard). */
		gtk_widget_destroy(w);
		return TRUE;
	case GDK_KEY_f:
		gtk_widget_grab_focus(search);
		return TRUE;
	case GDK_KEY_bracketleft:
		on_back(NULL, NULL);
		return TRUE;
	case GDK_KEY_bracketright:
		on_forward(NULL, NULL);
		return TRUE;
	case GDK_KEY_l:
		on_show_all(NULL, NULL);
		return TRUE;
	}
	return FALSE;
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	if (current && current->hidden)
		current->hidden();
	current = NULL;
	settings_window = NULL;
}

/* g4-wm draws the title bar in the toolbar's colour, with no line between: one band. */
static void on_realize(GtkWidget *w, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(w), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}

static GtkWidget *tool_button(const char *icon, const char *tip, GCallback cb)
{
	GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	gtk_widget_set_can_focus(b, FALSE);
	g_signal_connect(b, "clicked", cb, NULL);
	return b;
}

/* ---- The menu bar's menus (g4menu.h): each item an action of System Settings' ---- */

static void a_close(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; if (settings_window) gtk_widget_destroy(settings_window); }
static void a_find(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(search); }
static void a_back(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_back(NULL, NULL); }
static void a_forward(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_forward(NULL, NULL); }
static void a_show_all(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_show_all(NULL, NULL); }

/* View > a pane, as its tile */
static void a_pane(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	settings_show_pane(g_variant_get_string(v, NULL));
}

static const GActionEntry actions[] = {
	{"close", a_close, NULL, NULL, NULL, {0}}, {"quit", a_close, NULL, NULL, NULL, {0}},
	{"find", a_find, NULL, NULL, NULL, {0}}, {"back", a_back, NULL, NULL, NULL, {0}},
	{"forward", a_forward, NULL, NULL, NULL, {0}}, {"show-all", a_show_all, NULL, NULL, NULL, {0}},
	{"pane", a_pane, "s", NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"System Settings", NULL, NULL},
	{"Hide System Settings", "app.hide", "<Primary>h"}, {"-", NULL, NULL},
	{"Quit System Settings", "app.quit", "<Primary>q"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL}, {"Find", "app.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"Back", "app.back", "<Primary>bracketleft"}, {"Forward", "app.forward", "<Primary>bracketright"},
	{"Show All", "app.show-all", "<Primary>l"}, {"-", NULL, NULL}, {"=", "panes", NULL},
};

static void menus_install(GtkApplication *app)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	GMenu *list = g4_menu_part(app, "panes");   /* (every pane, as the grid has them) */
	for (guint i = 0; i < N_PANES; i++) {
		GMenuItem *it = g_menu_item_new(panes[i].title, NULL);
		g_menu_item_set_action_and_target_value(it, "app.pane", g_variant_new_string(panes[i].id));
		g_menu_append_item(list, it);
		g_object_unref(it);
	}
}

static void make_window(GtkApplication *app)
{
	menus_install(app);
	history = g_ptr_array_new();
	settings_window = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(settings_window), "System Settings");
	gtk_window_set_icon_name(GTK_WINDOW(settings_window), "g4-settings");
	gtk_window_set_default_size(GTK_WINDOW(settings_window), WINDOW_W, 440);
	gtk_window_set_position(GTK_WINDOW(settings_window), GTK_WIN_POS_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(settings_window), "g4s-window");
	g_signal_connect(settings_window, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(settings_window, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(settings_window, "realize", G_CALLBACK(on_realize), NULL);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(settings_window), box);

	/* The toolbar: back and forward together, Show All, the search field (the pane's name is
	 * the window's title, in the title bar above, which g4-wm draws as part of it). */
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "g4-toolbar");
	g_object_set_data(G_OBJECT(settings_window), "toolbar", bar);
	GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(nav), "linked");
	gtk_widget_set_valign(nav, GTK_ALIGN_CENTER);
	back_button = tool_button("go-previous-symbolic", "Back", G_CALLBACK(on_back));
	forward_button = tool_button("go-next-symbolic", "Forward", G_CALLBACK(on_forward));
	gtk_box_pack_start(GTK_BOX(nav), back_button, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(nav), forward_button, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), nav, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), tool_button("view-app-grid-symbolic", "Show All", G_CALLBACK(on_show_all)), FALSE, FALSE, 0);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(search), 18);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	g_signal_connect(search, "activate", G_CALLBACK(on_search_activate), NULL);
	gtk_widget_set_valign(search, GTK_ALIGN_CENTER);
	gtk_box_pack_end(GTK_BOX(bar), search, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);

	stack = gtk_stack_new();
	gtk_stack_set_vhomogeneous(GTK_STACK(stack), FALSE);
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
	home = make_home();
	gtk_stack_add_named(GTK_STACK(stack), home, "all");
	gtk_box_pack_start(GTK_BOX(box), stack, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), make_footer(), FALSE, FALSE, 0);
	/* Its parts shown, not yet the window: it is shown once at its size (fit_window),
	 * by gtk_window_present. */
	gtk_widget_show_all(box);
}

static int on_command_line(GApplication *app, GApplicationCommandLine *cl, gpointer u)
{
	(void)u;
	int argc;
	g_auto(GStrv) argv = g_application_command_line_get_arguments(cl, &argc);
	const char *want = argc > 1 ? argv[1] : g_getenv("G4_SETTINGS_PANE");
	if (want && !pane_named(want)) {
		g_application_command_line_printerr(cl, "g4-settings: no pane called %s\n", want);
		return 2;
	}
	gboolean fresh = !settings_window;
	if (fresh)
		make_window(GTK_APPLICATION(app));
	if (want)
		settings_show_pane(want);
	else if (fresh)
		go(NULL, TRUE);
	gtk_window_present(GTK_WINDOW(settings_window));
	if (fresh)
		gtk_window_set_focus(GTK_WINDOW(settings_window), NULL);   /* ("Search" showing; typing finds it: on_key) */
	return 0;
}

static void on_startup(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	ui_init_css();
}

/* Is there a session bus to find a running System Settings on? Without one GLib would
 * start one (dbus-launch), which is slow and leaves it behind. */
static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--apply")) {
		execl(SETTINGSD, "g4-settingsd", "--once", (char *)NULL);
		perror("g4-settings: " SETTINGSD);
		return 1;
	}
	if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
		printf("usage: g4-settings [PANE]     open System Settings, at PANE\n"
		       "       g4-settings --apply    apply the keyboard, trackpad, screens and sound settings now\n"
		       "panes:");
		for (guint i = 0; i < N_PANES; i++)
			printf(" %s", panes[i].id);
		printf("\n");
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--version")) {
		printf("System Settings %s (g4-settings), for G4 Linux\n", SETTINGS_VERSION);
		return 0;
	}
	/* WM_CLASS ("g4-settings", "System Settings"): the menu bar calls it System Settings. */
	g_set_prgname("g4-settings");
	g_set_application_name("System Settings");
	gdk_set_program_class("System Settings");
	gdk_set_allowed_backends("x11");
	GApplicationFlags flags = G_APPLICATION_HANDLES_COMMAND_LINE;
	if (!have_session_bus() || g_getenv("G4_SETTINGS_NO_UNIQUE"))
		flags |= G_APPLICATION_NON_UNIQUE;
	GtkApplication *app = gtk_application_new(SETTINGS_APP_ID, flags);
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "command-line", G_CALLBACK(on_command_line), NULL);
	int status = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return status;
}
