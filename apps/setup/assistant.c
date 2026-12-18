/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-setup-assistant: the first time a Mac with G4 Linux starts, a few questions over its
 * wallpaper, frosted, one at a time, in a card in the middle of the screen.
 *
 * Two halves, for the two ways G4 Linux is installed:
 *
 *   --system      before the login window, as root, when "Install G4 Linux" made no
 *                 account (/etc/g4linux/setup-pending; the g4-setup-assistant service
 *                 runs it in an X server of its own). Welcome; Country or Region (the
 *                 language's formats and the time zone); Keyboard (the kind this Mac has,
 *                 read from it); Wi-Fi (iwd); the account (name, picture, password). Then
 *                 it makes the account, and the login keychain from its password, sets the
 *                 keyboard, time zone, formats and computer name, and hands the new
 *                 account's first session straight to g4-dm (no second login: see
 *                 handoff_start).
 *
 *   --after-film  at the first login, after the welcome film, which execs it: only when
 *                 ~/.config/g4linux/setup-user says there's something to do (the installer
 *                 and --system leave it for each account they make). Wi-Fi (if there's no
 *                 connection), Light, Dark or Auto and the accent, the wallpaper, Help
 *                 Improve G4 Linux (off unless ticked), and Done. As the person.
 *
 *   --user        the second half whatever the marker says.
 *
 * Tests: G4_SETUP_DRY=1 changes nothing (what it would run goes to standard error);
 * G4_SETUP_ROOT and G4_SETUP_DATA put the system's files elsewhere; G4_IWD_BUS=session
 * talks to a stand-in iwd; --page ID opens at a page; G4_SETUP_SAY_PAGE=1 names each page
 * on standard error as it's shown.
 */
#define _GNU_SOURCE
#include "setup-ui.h"

#include <gdk/gdkx.h>
#include <X11/Xatom.h>
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <grp.h>
#include <math.h>
#include <pwd.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define G4_SETUP "/usr/libexec/g4linux/g4-setup"
#define KEYCHAIND "/usr/libexec/g4-keychaind"
#define PENDING "/etc/g4linux/setup-pending"
#define HANDOFF "/run/g4-setup-handoff"        /* g4-dm's one hand-over (apps/dm/dm.h) */
#define IWD "net.connman.iwd"
#define AGENT_PATH "/org/g4linux/SetupWifiAgent"

static gboolean system_mode, after_film, dry;
static int SW, SH;
static GtkWidget *win, *bg, *card, *stack, *back_btn, *go_btn, *link_btn;
static cairo_surface_t *backdrop, *desk_shot;
static double fade = 0;            /* 0..1: from the desktop (or black) to the backdrop */
static gint64 fade_start;
static GPid music;

/* ---- The pages ---- */

typedef struct {
	const char *id;
	GtkWidget *(*build)(void);
	void (*shown)(void);
	gboolean (*leave)(void);        /* Continue: FALSE stays (it said why) */
	gboolean (*wanted)(void);       /* NULL: always */
	const char *go;                 /* Continue's words (NULL: "Continue") */
	GtkWidget *page;
} Page;

static Page *pages;
static int n_pages, cur = -1;
static void go_to(int i, int dir);
static void next_page(void);
static void page_buttons(void);

static void destroy_child(GtkWidget *w, gpointer u)
{
	(void)u;
	gtk_widget_destroy(w);
}

static void say_run(const char *const *argv)
{
	g_autofree char *s = g_strjoinv(" ", (char **)argv);
	g_printerr("would run: %s\n", s);
}

/* Run a program and wait: TRUE if it worked. input (or NULL) on its standard input. */
static gboolean run(const char *const *argv, const char *input, char **err)
{
	if (dry) {
		say_run(argv);
		return TRUE;
	}
	g_autoptr(GSubprocess) p = g_subprocess_newv(argv, (input ? G_SUBPROCESS_FLAGS_STDIN_PIPE : G_SUBPROCESS_FLAGS_STDIN_INHERIT) |
							  G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_PIPE, NULL);
	if (!p) {
		if (err)
			*err = g_strdup_printf("%s couldn't be started.", argv[0]);
		return FALSE;
	}
	g_autofree char *e = NULL;
	g_subprocess_communicate_utf8(p, input, NULL, NULL, &e, NULL);
	gboolean ok = g_subprocess_get_if_exited(p) && g_subprocess_get_exit_status(p) == 0;
	if (!ok) {
		g_printerr("g4-setup-assistant: %s failed: %s\n", argv[0], e ? e : "");
		if (err)
			*err = g_strdup(e && *e ? g_strstrip(e) : argv[0]);
	}
	return ok;
}

/* ---- The card's parts ---- */

static GtkWidget *header(const char *icon, GdkPixbuf *pic, const char *title, const char *subtitle)
{
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	if (pic)
		gtk_box_pack_start(GTK_BOX(b), gtk_image_new_from_pixbuf(pic), FALSE, FALSE, 0);
	else if (icon)
		gtk_box_pack_start(GTK_BOX(b), sui_icon(icon, 64), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(b), sui_label(title, "gs-title", .5, 40), FALSE, FALSE, 4);
	if (subtitle)
		gtk_box_pack_start(GTK_BOX(b), sui_label(subtitle, "gs-subtitle", .5, 64), FALSE, FALSE, 0);
	gtk_widget_set_margin_bottom(b, 14);
	return b;
}

static GtkWidget *page_new(const char *icon, GdkPixbuf *pic, const char *title, const char *subtitle)
{
	GtkWidget *p = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_box_pack_start(GTK_BOX(p), header(icon, pic, title, subtitle), FALSE, FALSE, 0);
	return p;
}

/* A list in a white box, scrolled, h pixels high. */
static GtkWidget *list_box(GtkWidget **list, int h)
{
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(sw), h);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), h);
	sui_class(sw, "gs-box");
	*list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(*list), GTK_SELECTION_BROWSE);
	/* a click chooses; a double-click (or Return) goes on */
	gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(*list), FALSE);
	gtk_container_add(GTK_CONTAINER(sw), *list);
	gtk_widget_set_size_request(sw, 420, -1);
	gtk_widget_set_halign(sw, GTK_ALIGN_CENTER);
	return sw;
}

static GtkWidget *error_label(void)
{
	GtkWidget *l = sui_label("", "gs-error", .5, 60);
	gtk_widget_set_no_show_all(l, TRUE);
	return l;
}

static void show_error(GtkWidget *l, const char *text)
{
	gtk_label_set_text(GTK_LABEL(l), text ? text : "");
	gtk_widget_set_visible(l, text && *text);
}

/* ===================================================================== */
/* Welcome (--system)                                                     */

static GtkWidget *build_welcome(void)
{
	const Machine *m = sui_machine();
	g_autoptr(GdkPixbuf) logo = sui_logo(132);
	g_autofree char *sub = g_strdup_printf("Let's set up your %s. It takes a few minutes.", m->kind);
	GtkWidget *p = page_new(NULL, logo, "Welcome", sub);
	gtk_widget_set_valign(p, GTK_ALIGN_CENTER);
	gtk_widget_set_vexpand(p, TRUE);
	gtk_box_pack_start(GTK_BOX(p), sui_label("Kia ora, and welcome to G4 Linux 27 Tasman.", "gs-body", .5, 60), FALSE, FALSE, 0);
	return p;
}

/* ===================================================================== */
/* Country or Region                                                      */

typedef struct {
	const char *code, *name;
	const char *lang;           /* LANG: English, in the country's own spelling where there is one */
	const char *formats;        /* LC_TIME, LC_MONETARY, LC_PAPER, LC_MEASUREMENT (NULL: LANG's) */
	const char *zone;           /* the usual time zone */
	const char *keyboard;       /* g4-setup's keyboard */
} Country;

static const Country REGIONS[] = {
	{"NZ", "New Zealand", "en_NZ.UTF-8", NULL, "Pacific/Auckland", "nz-mac"},
	{"AU", "Australia", "en_AU.UTF-8", NULL, "Australia/Sydney", "us-mac"},
	{"GB", "United Kingdom", "en_GB.UTF-8", NULL, "Europe/London", "gb-mac"},
	{"IE", "Ireland", "en_IE.UTF-8", NULL, "Europe/Dublin", "gb-mac"},
	{"US", "United States", "en_US.UTF-8", NULL, "America/New_York", "us-mac"},
	{"CA", "Canada", "en_CA.UTF-8", NULL, "America/Toronto", "us-mac"},
	{"ZA", "South Africa", "en_ZA.UTF-8", NULL, "Africa/Johannesburg", "us-mac"},
	{"SG", "Singapore", "en_SG.UTF-8", NULL, "Asia/Singapore", "us-mac"},
	{"DE", "Germany", "en_GB.UTF-8", "de_DE.UTF-8", "Europe/Berlin", "de-mac"},
	{"AT", "Austria", "en_GB.UTF-8", "de_AT.UTF-8", "Europe/Vienna", "de-mac"},
	{"FR", "France", "en_GB.UTF-8", "fr_FR.UTF-8", "Europe/Paris", "fr-mac"},
	{"ES", "Spain", "en_GB.UTF-8", "es_ES.UTF-8", "Europe/Madrid", "es-mac"},
	{"IT", "Italy", "en_GB.UTF-8", "it_IT.UTF-8", "Europe/Rome", "it-mac"},
	{"NL", "Netherlands", "en_GB.UTF-8", "nl_NL.UTF-8", "Europe/Amsterdam", "us-mac"},
};
#define N_REGIONS ((int)G_N_ELEMENTS(REGIONS))

static int region = 0;
static char *zone;                  /* the time zone chosen */
static GtkWidget *region_list, *zone_combo, *zone_row;

/* The country's time zones, from zone1970.tab ("NZ\t-3652+17446\tPacific/Auckland\tNew Zealand time"). */
static GPtrArray *zones_of(const char *code)
{
	GPtrArray *z = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *f = sui_sys("/usr/share/zoneinfo/zone1970.tab"), *text = NULL;
	if (g_file_get_contents(f, &text, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
		for (char **l = lines; *l; l++) {
			if (**l == '#')
				continue;
			g_auto(GStrv) c = g_strsplit(*l, "\t", 4);
			if (g_strv_length(c) < 3)
				continue;
			g_auto(GStrv) codes = g_strsplit(c[0], ",", -1);
			if (g_strv_contains((const char *const *)codes, code))
				g_ptr_array_add(z, g_strdup(c[2]));
		}
	}
	return z;
}

/* "Australia/Adelaide" -> "Adelaide"; "America/Argentina/Buenos_Aires" -> "Buenos Aires" */
static char *zone_city(const char *z)
{
	const char *slash = strrchr(z, '/');
	char *c = g_strdup(slash ? slash + 1 : z);
	g_strdelimit(c, "_", ' ');
	return c;
}

static void on_zone(GtkComboBox *c, gpointer u)
{
	(void)u;
	const char *id = gtk_combo_box_get_active_id(c);
	if (id)
		g_free(zone), zone = g_strdup(id);
}

static void fill_zones(void)
{
	const Country *r = &REGIONS[region];
	g_free(zone);
	zone = g_strdup(r->zone);
	g_autoptr(GPtrArray) z = zones_of(r->code);
	g_signal_handlers_block_by_func(zone_combo, on_zone, NULL);
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(zone_combo));
	for (guint i = 0; i < z->len; i++) {
		g_autofree char *city = zone_city(g_ptr_array_index(z, i));
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(zone_combo), g_ptr_array_index(z, i), city);
	}
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(zone_combo), r->zone);
	g_signal_handlers_unblock_by_func(zone_combo, on_zone, NULL);
	gtk_widget_set_visible(zone_row, z->len > 1);
}

static void on_region(GtkListBox *l, GtkListBoxRow *row, gpointer u)
{
	(void)l; (void)u;
	if (!row)
		return;
	region = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "region"));
	fill_zones();
}

/* The list has the keyboard, as the Mac's does: arrows choose, Return goes on. */
static void focus_selected(GtkWidget *list)
{
	GtkListBoxRow *r = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
	if (r)
		gtk_widget_grab_focus(GTK_WIDGET(r));
}

static void region_shown(void)
{
	focus_selected(region_list);
}

static GtkWidget *build_region(void)
{
	GtkWidget *p = page_new("preferences-desktop-locale", NULL, "Select Your Country or Region",
				"This sets your Mac's time zone, and how it writes dates, times and money.");
	GtkWidget *sw = list_box(&region_list, 236);
	for (int i = 0; i < N_REGIONS; i++) {
		GtkWidget *l = sui_label(REGIONS[i].name, "gs-body", 0, 0);
		gtk_list_box_insert(GTK_LIST_BOX(region_list), l, -1);
		g_object_set_data(G_OBJECT(gtk_widget_get_parent(l)), "region", GINT_TO_POINTER(i));
	}
	g_signal_connect(region_list, "row-selected", G_CALLBACK(on_region), NULL);
	g_signal_connect_swapped(region_list, "row-activated", G_CALLBACK(next_page), NULL);
	gtk_box_pack_start(GTK_BOX(p), sw, FALSE, FALSE, 0);
	zone_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_halign(zone_row, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(zone_row), sui_label("Time zone:", "gs-body", 1, 0), FALSE, FALSE, 0);
	zone_combo = gtk_combo_box_text_new();
	g_signal_connect(zone_combo, "changed", G_CALLBACK(on_zone), NULL);
	gtk_box_pack_start(GTK_BOX(zone_row), zone_combo, FALSE, FALSE, 0);
	sui_hideable(zone_row);
	gtk_box_pack_start(GTK_BOX(p), zone_row, FALSE, FALSE, 6);
	gtk_list_box_select_row(GTK_LIST_BOX(region_list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(region_list), 0));
	return p;
}

/* ===================================================================== */
/* Keyboard                                                               */

typedef struct {
	const char *id, *name, *xkb, *variant;
	char kind;                  /* 'A' ANSI, 'I' ISO: the keyboards it's made for */
} Layout;

static const Layout LAYOUTS[] = {
	{"nz-mac", "New Zealand", "nz", NULL, 'A'},
	{"us-mac", "U.S.", "us", "mac", 'A'},
	{"gb-mac", "British", "gb", "mac", 'I'},
	{"de-mac", "German", "de", "mac", 'I'},
	{"fr-mac", "French", "fr", "mac", 'I'},
	{"es-mac", "Spanish", "es", "mac", 'I'},
	{"it-mac", "Italian", "it", "mac", 'I'},
	{"gb", "British (PC keyboard)", "gb", NULL, 'I'},
	{"us", "U.S. (PC keyboard)", "us", NULL, 'A'},
};
#define N_LAYOUTS ((int)G_N_ELEMENTS(LAYOUTS))

static int layout = 0;
static char keyboard_kind;          /* what the Mac's keyboard says it is: 'A', 'I', 'J' or 0 */
static GtkWidget *layout_list, *kind_label, *try_entry;
static gboolean layout_by_hand, layout_filling, layout_ready;

static gboolean in_list(int v, const int *list, int n)
{
	for (int i = 0; i < n; i++)
		if (list[i] == v)
			return TRUE;
	return FALSE;
}

/* The built-in keyboard's kind. ADB (the PowerBooks to 2004, the iBooks): the kernel's
 * adbhid gives each keyboard the product (address << 12 | 2 << 8 | handler id), and the
 * handler id is the layout. USB (the 2005 PowerBooks, Apple's own keyboards): Apple's
 * product numbers, ANSI, ISO and JIS in threes. */
static char detect_keyboard(void)
{
	static const int adb_ansi[] = {0x01, 0x02, 0x03, 0x06, 0x08, 0x0c, 0x10, 0x18, 0x1b, 0x1c, 0xc0, 0xc3, 0xc6};
	static const int adb_iso[] = {0x04, 0x05, 0x07, 0x09, 0x0d, 0x11, 0x14, 0x19, 0x1d, 0xc1, 0xc4, 0xc7};
	static const int adb_jis[] = {0x12, 0x15, 0x16, 0x17, 0x1a, 0x1e, 0xc2, 0xc5, 0xc8, 0xc9};
	g_autofree char *f = sui_sys("/proc/bus/input/devices"), *text = NULL;
	if (!g_file_get_contents(f, &text, NULL, NULL))
		return 0;
	char found = 0;
	g_auto(GStrv) blocks = g_strsplit(text, "\n\n", -1);
	for (char **b = blocks; *b && !found; b++) {
		unsigned bus = 0, vendor = 0, product = 0;
		const char *i = strstr(*b, "I: Bus=");
		if (!i || sscanf(i, "I: Bus=%x Vendor=%x Product=%x", &bus, &vendor, &product) != 3)
			continue;
		if (!strstr(*b, "kbd"))
			continue;
		if (bus == 0x17 && strstr(*b, "ADB keyboard")) {
			int h = product & 0xff;
			found = in_list(h, adb_ansi, G_N_ELEMENTS(adb_ansi)) ? 'A' : in_list(h, adb_iso, G_N_ELEMENTS(adb_iso)) ? 'I'
				: in_list(h, adb_jis, G_N_ELEMENTS(adb_jis)) ? 'J' : 0;
		} else if (bus == 0x03 && vendor == 0x05ac && product >= 0x020e && product <= 0x0225) {
			/* 020e/020f: Fountain (ANSI, ISO); 0214 on: Geyser, Geyser 3, Geyser 4, the aluminium ones */
			if (product == 0x020e)
				found = 'A';
			else if (product == 0x020f)
				found = 'I';
			else if (product >= 0x0214)
				found = "AIJ"[(product - 0x0214) % 3];
		}
	}
	return found;
}

/* The region's keyboard, unless the Mac's own says otherwise: an ISO keyboard (a key beside
 * the left Shift) in an ANSI country came from Britain or Europe; an ANSI one in Britain
 * from America. */
static int suggested_layout(void)
{
	const char *id = REGIONS[region].keyboard;
	int k = 0;
	for (int i = 0; i < N_LAYOUTS; i++)
		if (!strcmp(LAYOUTS[i].id, id))
			k = i;
	if (keyboard_kind == 'I' && LAYOUTS[k].kind == 'A')
		return 2;           /* British */
	if (keyboard_kind == 'A' && LAYOUTS[k].kind == 'I' && !strcmp(LAYOUTS[k].id, "gb-mac"))
		return 1;           /* U.S. */
	return k;
}

static void apply_layout(void)
{
	const Layout *l = &LAYOUTS[layout];
	g_autofree char *prog = g_find_program_in_path("setxkbmap");
	if (!prog)
		return;
	const char *argv[] = {prog, "-layout", l->xkb, "-variant", l->variant ? l->variant : "", NULL};
	g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL);
}

static void on_layout(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb; (void)u;
	if (!row)
		return;
	layout = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "layout"));
	/* (the list picks its first row by itself as it's shown: only a change after that is the person's) */
	if (!layout_filling && layout_ready)
		layout_by_hand = TRUE;
	apply_layout();
}

static GtkWidget *build_keyboard(void)
{
	keyboard_kind = detect_keyboard();
	GtkWidget *p = page_new("input-keyboard", NULL, "Select Your Keyboard", NULL);
	const char *kind = sui_machine()->kind;
	g_autofree char *say = keyboard_kind == 'I'
		? g_strdup_printf("This %s's keyboard is the international (ISO) kind, with a key beside the left Shift.", kind)
		: keyboard_kind == 'A' ? g_strdup_printf("This %s's keyboard is the American (ANSI) kind, as New Zealand's are.", kind)
		: keyboard_kind == 'J' ? g_strdup_printf("This %s's keyboard is the Japanese (JIS) kind. Choose the layout nearest to it.", kind)
		: g_strdup("Choose the layout printed on your keyboard.");
	kind_label = sui_label(say, "gs-subtitle", .5, 64);
	gtk_box_pack_start(GTK_BOX(p), kind_label, FALSE, FALSE, 0);
	GtkWidget *sw = list_box(&layout_list, 206);
	for (int i = 0; i < N_LAYOUTS; i++) {
		GtkWidget *l = sui_label(LAYOUTS[i].name, "gs-body", 0, 0);
		gtk_list_box_insert(GTK_LIST_BOX(layout_list), l, -1);
		g_object_set_data(G_OBJECT(gtk_widget_get_parent(l)), "layout", GINT_TO_POINTER(i));
	}
	g_signal_connect(layout_list, "row-selected", G_CALLBACK(on_layout), NULL);
	g_signal_connect_swapped(layout_list, "row-activated", G_CALLBACK(next_page), NULL);
	gtk_box_pack_start(GTK_BOX(p), sw, FALSE, FALSE, 0);
	try_entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(try_entry), "Type here to try your keyboard");
	gtk_widget_set_size_request(try_entry, 420, -1);
	gtk_widget_set_halign(try_entry, GTK_ALIGN_CENTER);
	sui_class(try_entry, "gs-entry");
	gtk_box_pack_start(GTK_BOX(p), try_entry, FALSE, FALSE, 6);
	return p;
}

static void keyboard_shown(void)
{
	if (!layout_by_hand)
		layout = suggested_layout();
	layout_filling = TRUE;
	gtk_list_box_select_row(GTK_LIST_BOX(layout_list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(layout_list), layout));
	layout_filling = FALSE;
	apply_layout();
	focus_selected(layout_list);
	layout_ready = TRUE;
}

/* ===================================================================== */
/* Wi-Fi (iwd, over D-Bus)                                                */

typedef struct {
	char *path, *name, *type;
	gboolean connected, known;
	int signal;                 /* 100 * dBm */
} Net;

static GDBusConnection *bus;
static char *station;
static GPtrArray *nets;
static GtkWidget *wifi_list, *wifi_status, *wifi_pw_row, *wifi_pw, *wifi_join, *wifi_none, *wifi_box;
static char *joining, *pending_pw;     /* the network being joined, and its password for the agent */
static guint wifi_timer;
static gboolean agent_up, wifi_filling, wifi_error;   /* wifi_error: a failed join's words stay until the next choice */
static char *wifi_seen;             /* what the list shows, so it's only made again when that changes */

static void net_free(Net *n)
{
	g_free(n->path), g_free(n->name), g_free(n->type);
	g_free(n);
}

static GDBusConnection *iwd_bus(void)
{
	if (!bus)
		bus = g_bus_get_sync(g_strcmp0(g_getenv("G4_IWD_BUS"), "session") ? G_BUS_TYPE_SYSTEM : G_BUS_TYPE_SESSION, NULL, NULL);
	return bus;
}

/* Is this Mac on a network already (a default route)? */
static gboolean online(void)
{
	if (g_getenv("G4_SETUP_ONLINE"))
		return !strcmp(g_getenv("G4_SETUP_ONLINE"), "1");
	g_autofree char *text = NULL;
	if (!g_file_get_contents("/proc/net/route", &text, NULL, NULL))
		return FALSE;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (char **l = lines + (lines[0] ? 1 : 0); *l; l++) {
		char ifc[32];
		unsigned dest;
		if (sscanf(*l, "%31s %x", ifc, &dest) == 2 && dest == 0 && strcmp(ifc, "lo"))
			return TRUE;
	}
	return FALSE;
}

static void wifi_scan(void)
{
	GDBusConnection *c = iwd_bus();
	if (c && station)
		g_dbus_connection_call(c, IWD, station, "net.connman.iwd.Station", "Scan", NULL, NULL, G_DBUS_CALL_FLAGS_NONE,
				       5000, NULL, NULL, NULL);
}

/* The networks in reach, strongest first. */
static void wifi_read(void)
{
	g_clear_pointer(&nets, g_ptr_array_unref);
	nets = g_ptr_array_new_with_free_func((GDestroyNotify)net_free);
	GDBusConnection *c = iwd_bus();
	if (!c)
		return;
	g_autoptr(GVariant) objs = g_dbus_connection_call_sync(c, IWD, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
							       NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
	if (!objs)
		return;
	g_autoptr(GVariant) dict = g_variant_get_child_value(objs, 0);
	GVariantIter it;
	const char *path;
	GVariant *ifaces;
	g_clear_pointer(&station, g_free);
	g_variant_iter_init(&it, dict);
	while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
		g_autoptr(GVariant) st = g_variant_lookup_value(ifaces, "net.connman.iwd.Station", G_VARIANT_TYPE("a{sv}"));
		if (st && !station)
			station = g_strdup(path);
		g_variant_unref(ifaces);
	}
	if (!station)
		return;
	g_autoptr(GVariant) ordered = g_dbus_connection_call_sync(c, IWD, station, "net.connman.iwd.Station", "GetOrderedNetworks",
								  NULL, G_VARIANT_TYPE("(a(on))"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
	if (!ordered)
		return;
	g_autoptr(GVariant) list = g_variant_get_child_value(ordered, 0);
	GVariantIter li;
	const char *np;
	gint16 signal;
	g_variant_iter_init(&li, list);
	while (g_variant_iter_next(&li, "(&on)", &np, &signal)) {
		g_autoptr(GVariant) ifs = g_variant_lookup_value(dict, np, G_VARIANT_TYPE("a{sa{sv}}"));
		g_autoptr(GVariant) props = ifs ? g_variant_lookup_value(ifs, "net.connman.iwd.Network", G_VARIANT_TYPE("a{sv}")) : NULL;
		if (!props)
			continue;
		Net *n = g_new0(Net, 1);
		n->path = g_strdup(np);
		n->signal = signal;
		if (!g_variant_lookup(props, "Name", "s", &n->name))
			n->name = g_strdup("(no name)");
		if (!g_variant_lookup(props, "Type", "s", &n->type))
			n->type = g_strdup("psk");
		g_variant_lookup(props, "Connected", "b", &n->connected);
		const char *known = NULL;
		n->known = g_variant_lookup(props, "KnownNetwork", "&o", &known);
		g_ptr_array_add(nets, n);
	}
}

/* Signal bars, and a padlock for a network with a password. */
static gboolean on_bars_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	int bars = GPOINTER_TO_INT(u) & 7;
	gboolean lock = GPOINTER_TO_INT(u) & 8;
	GdkRGBA fg;
	gtk_style_context_get_color(gtk_widget_get_style_context(w), gtk_widget_get_state_flags(w), &fg);
	double h = gtk_widget_get_allocated_height(w), x = 2;
	if (lock) {
		gdk_cairo_set_source_rgba(cr, &fg);
		cairo_rectangle(cr, x, h / 2 - 1, 8, 7);
		cairo_fill(cr);
		cairo_set_line_width(cr, 1.4);
		cairo_arc(cr, x + 4, h / 2 - 1, 2.6, G_PI, 2 * G_PI);
		cairo_stroke(cr);
	}
	x = 16;
	for (int i = 0; i < 4; i++) {
		double bh = 3 + i * 3;
		fg.alpha = i < bars ? 1 : .25;
		gdk_cairo_set_source_rgba(cr, &fg);
		cairo_rectangle(cr, x + i * 4.5, h / 2 + 6 - bh, 3, bh);
		cairo_fill(cr);
	}
	return TRUE;
}

static int bars_of(int signal)
{
	return signal >= -6000 ? 4 : signal >= -6700 ? 3 : signal >= -7500 ? 2 : 1;
}

static Net *net_selected(void)
{
	GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(wifi_list));
	const char *path = row ? g_object_get_data(G_OBJECT(row), "path") : NULL;
	for (guint i = 0; path && nets && i < nets->len; i++) {
		Net *n = g_ptr_array_index(nets, i);
		if (!strcmp(n->path, path))
			return n;
	}
	return NULL;
}

static void wifi_pw_update(void)
{
	Net *n = net_selected();
	gboolean needs = n && !n->connected && !n->known && strcmp(n->type, "open");
	gtk_widget_set_visible(wifi_pw_row, needs || (n && !n->connected));
	gtk_widget_set_visible(wifi_pw, needs);
	if (n && !n->connected) {
		g_autofree char *j = g_strdup_printf("Join “%s”", n->name);
		gtk_button_set_label(GTK_BUTTON(wifi_join), j);
		if (!joining && !wifi_error) {
			g_autofree char *say = needs ? g_strdup_printf("Type the password for “%s”, then Join.", n->name)
						     : g_strdup_printf("“%s” is open: no password needed.", n->name);
			gtk_label_set_text(GTK_LABEL(wifi_status), say);
		}
	}
	gtk_widget_set_sensitive(wifi_join, !joining);
}

static void wifi_fill(void)
{
	g_autofree char *keep = NULL;
	Net *sel = wifi_list ? net_selected() : NULL;
	if (sel)
		keep = g_strdup(sel->path);
	wifi_read();
	gboolean have = station != NULL;
	gtk_widget_set_visible(wifi_box, have);
	gtk_widget_set_visible(wifi_none, !have);
	if (!have) {
		/* The Titaniums' AirPort card is the original one (802.11b, Lucent): it has had no
		 * Linux driver for years, and could only use WEP, which anyone nearby can break. */
		gboolean titanium = g_str_has_prefix(sui_machine()->model, "PowerBook3,");
		gtk_label_set_text(GTK_LABEL(wifi_none), online()
			? "This Mac is connected by Ethernet. You can join Wi-Fi later from the menu bar."
			: titanium
			? "This PowerBook's AirPort card is the first kind, which can't join today's networks safely. Connect an "
			  "Ethernet cable now, or plug in a USB Wi-Fi adapter (Help lists ones that work), then join from the menu bar."
			: "No Wi-Fi was found. Connect an Ethernet cable now, or plug in a USB Wi-Fi adapter (Help lists ones that "
			  "work), or join a network later from the menu bar.");
		return;
	}
	const char *connected = NULL;
	GString *seen = g_string_new(NULL);
	for (guint i = 0; i < nets->len; i++) {
		Net *n = g_ptr_array_index(nets, i);
		g_string_append_printf(seen, "%s|%d|%d|%s\n", n->path, n->connected, bars_of(n->signal), n->type);
		if (n->connected)
			connected = n->name;
	}
	if (!g_strcmp0(seen->str, wifi_seen)) {
		g_string_free(seen, TRUE);
		goto status;
	}
	g_free(wifi_seen);
	wifi_seen = g_string_free(seen, FALSE);
	wifi_filling = TRUE;
	gtk_container_foreach(GTK_CONTAINER(wifi_list), destroy_child, NULL);
	GtkListBoxRow *select = NULL;
	for (guint i = 0; i < nets->len; i++) {
		Net *n = g_ptr_array_index(nets, i);
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		GtkWidget *tick = gtk_image_new_from_icon_name(n->connected ? "emblem-ok-symbolic" : NULL, GTK_ICON_SIZE_MENU);
		gtk_widget_set_size_request(tick, 16, -1);
		gtk_box_pack_start(GTK_BOX(row), tick, FALSE, FALSE, 0);
		GtkWidget *name = sui_label(n->name, "gs-body", 0, 0);
		gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
		gtk_box_pack_start(GTK_BOX(row), name, TRUE, TRUE, 0);
		GtkWidget *bars = gtk_drawing_area_new();
		gtk_widget_set_size_request(bars, 36, 18);
		g_signal_connect(bars, "draw", G_CALLBACK(on_bars_draw),
				 GINT_TO_POINTER(bars_of(n->signal) | (strcmp(n->type, "open") ? 8 : 0)));
		gtk_box_pack_end(GTK_BOX(row), bars, FALSE, FALSE, 0);
		gtk_list_box_insert(GTK_LIST_BOX(wifi_list), row, -1);
		GtkListBoxRow *r = GTK_LIST_BOX_ROW(gtk_widget_get_parent(row));
		g_object_set_data_full(G_OBJECT(r), "path", g_strdup(n->path), g_free);
		if ((keep && !strcmp(keep, n->path)) || (!keep && n->connected))
			select = r;
	}
	gtk_widget_show_all(wifi_list);
	if (select)
		gtk_list_box_select_row(GTK_LIST_BOX(wifi_list), select);
	wifi_filling = FALSE;
status:
	if (!joining && !wifi_error) {
		g_autofree char *s = connected ? g_strdup_printf("Connected to “%s”.", connected)
					       : g_strdup(nets->len ? "Choose a network to join." : "Looking for networks…");
		gtk_label_set_text(GTK_LABEL(wifi_status), s);
	}
	wifi_pw_update();
}

static gboolean wifi_tick(gpointer u)
{
	(void)u;
	if (cur < 0 || strcmp(pages[cur].id, "wifi")) {
		wifi_timer = 0;
		return G_SOURCE_REMOVE;
	}
	wifi_fill();
	return G_SOURCE_CONTINUE;
}

/* ---- The agent: iwd asks it for the password typed in the card ---- */

static void on_agent_call(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
			  GVariant *args, GDBusMethodInvocation *inv, gpointer u)
{
	(void)c; (void)sender; (void)path; (void)iface; (void)args; (void)u;
	if (!strcmp(method, "RequestPassphrase") && pending_pw)
		g_dbus_method_invocation_return_value(inv, g_variant_new("(s)", pending_pw));
	else if (!strcmp(method, "Release") || !strcmp(method, "Cancel"))
		g_dbus_method_invocation_return_value(inv, NULL);
	else
		g_dbus_method_invocation_return_dbus_error(inv, "net.connman.iwd.Agent.Error.Canceled", "Not here");
}

static const char agent_xml[] =
	"<node><interface name='net.connman.iwd.Agent'>"
	"<method name='Release'/>"
	"<method name='RequestPassphrase'><arg type='o' direction='in'/><arg type='s' direction='out'/></method>"
	"<method name='RequestPrivateKeyPassphrase'><arg type='o' direction='in'/><arg type='s' direction='out'/></method>"
	"<method name='RequestUserNameAndPassword'><arg type='o' direction='in'/><arg type='s' direction='out'/><arg type='s' direction='out'/></method>"
	"<method name='RequestUserPassword'><arg type='o' direction='in'/><arg type='s' direction='in'/><arg type='s' direction='out'/></method>"
	"<method name='Cancel'><arg type='s' direction='in'/></method>"
	"</interface></node>";

static void agent_start(void)
{
	GDBusConnection *c = iwd_bus();
	if (!c || agent_up)
		return;
	static const GDBusInterfaceVTable vt = {on_agent_call, NULL, NULL, {0}};
	GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(agent_xml, NULL);
	if (info && g_dbus_connection_register_object(c, AGENT_PATH, info->interfaces[0], &vt, NULL, NULL, NULL))
		g_dbus_connection_call(c, IWD, "/net/connman/iwd", "net.connman.iwd.AgentManager", "RegisterAgent",
				       g_variant_new("(o)", AGENT_PATH), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
	if (info)
		g_dbus_node_info_unref(info);
	agent_up = TRUE;
}

static void on_joined(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &e);
	g_autofree char *name = g_steal_pointer(&joining);
	if (pending_pw) {
		explicit_bzero(pending_pw, strlen(pending_pw));
		g_clear_pointer(&pending_pw, g_free);
	}
	if (e) {
		g_autofree char *remote = g_dbus_error_get_remote_error(e);
		g_autofree char *s = g_strdup_printf("Couldn't join “%s”. %s", name,
			!g_strcmp0(remote, "net.connman.iwd.Failed") || !g_strcmp0(remote, "net.connman.iwd.InvalidFormat") ||
			!g_strcmp0(remote, "net.connman.iwd.Agent.Error.Canceled")
			? "Check the password and try again." : "Move closer to it, or try again.");
		gtk_label_set_text(GTK_LABEL(wifi_status), s);
		wifi_error = TRUE;
	} else {
		g_autofree char *s = g_strdup_printf("Connected to “%s”.", name);
		gtk_label_set_text(GTK_LABEL(wifi_status), s);
		gtk_entry_set_text(GTK_ENTRY(wifi_pw), "");
	}
	wifi_fill();
}

static void wifi_join_now(void)
{
	Net *n = net_selected();
	if (!n || n->connected || joining)
		return;
	gboolean needs = !n->known && strcmp(n->type, "open");
	const char *pw = gtk_entry_get_text(GTK_ENTRY(wifi_pw));
	if (needs && strlen(pw) < 8 && !strcmp(n->type, "psk")) {
		gtk_label_set_text(GTK_LABEL(wifi_status), "A Wi-Fi password has at least 8 characters.");
		wifi_error = TRUE;
		return;
	}
	agent_start();
	wifi_error = FALSE;
	g_free(pending_pw);
	pending_pw = needs ? g_strdup(pw) : NULL;
	joining = g_strdup(n->name);
	g_autofree char *s = g_strdup_printf("Joining “%s”…", n->name);
	gtk_label_set_text(GTK_LABEL(wifi_status), s);
	wifi_pw_update();
	g_dbus_connection_call(iwd_bus(), IWD, n->path, "net.connman.iwd.Network", "Connect", NULL, NULL,
			       G_DBUS_CALL_FLAGS_NONE, 60000, NULL, on_joined, NULL);
}

static void on_net_selected(GtkListBox *l, GtkListBoxRow *r, gpointer u)
{
	(void)l; (void)r; (void)u;
	if (!wifi_filling)
		wifi_error = FALSE;
	wifi_pw_update();
}

/* A network clicked: its password next, once the list has had its click. */
static gboolean focus_password(gpointer u)
{
	(void)u;
	if (gtk_widget_get_visible(wifi_pw))
		gtk_widget_grab_focus(wifi_pw);
	return G_SOURCE_REMOVE;
}

static gboolean on_list_released(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	g_idle_add(focus_password, NULL);
	return FALSE;
}

/* Return (or a double-click) on a network: its password if it needs one, else join. */
static void on_net_activated(GtkListBox *l, GtkListBoxRow *r, gpointer u)
{
	(void)l; (void)r; (void)u;
	if (gtk_widget_get_visible(wifi_pw) && !*gtk_entry_get_text(GTK_ENTRY(wifi_pw)))
		gtk_widget_grab_focus(wifi_pw);
	else
		wifi_join_now();
}

static GtkWidget *build_wifi(void)
{
	GtkWidget *p = page_new("network-wireless", NULL, "Select Your Wi-Fi Network",
				"Join a network now to get updates and the App Store. You can also do it later from the menu bar.");
	wifi_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_box_pack_start(GTK_BOX(wifi_box), list_box(&wifi_list, 196), FALSE, FALSE, 0);
	g_signal_connect(wifi_list, "row-selected", G_CALLBACK(on_net_selected), NULL);
	g_signal_connect(wifi_list, "row-activated", G_CALLBACK(on_net_activated), NULL);
	g_signal_connect_after(wifi_list, "button-release-event", G_CALLBACK(on_list_released), NULL);
	wifi_pw_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_halign(wifi_pw_row, GTK_ALIGN_CENTER);
	wifi_pw = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(wifi_pw), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(wifi_pw), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_placeholder_text(GTK_ENTRY(wifi_pw), "Password");
	gtk_widget_set_size_request(wifi_pw, 250, -1);
	sui_class(wifi_pw, "gs-entry");
	g_signal_connect_swapped(wifi_pw, "activate", G_CALLBACK(wifi_join_now), NULL);
	wifi_join = sui_button("Join", NULL, G_CALLBACK(wifi_join_now), NULL);
	gtk_box_pack_start(GTK_BOX(wifi_pw_row), wifi_pw, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(wifi_pw_row), wifi_join, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(wifi_pw, TRUE);
	gtk_widget_set_no_show_all(wifi_pw_row, TRUE);
	gtk_widget_show(wifi_join);
	gtk_box_pack_start(GTK_BOX(wifi_box), wifi_pw_row, FALSE, FALSE, 0);
	wifi_status = sui_label("", "gs-note", .5, 60);
	gtk_box_pack_start(GTK_BOX(wifi_box), wifi_status, FALSE, FALSE, 0);
	sui_hideable(wifi_box);
	gtk_box_pack_start(GTK_BOX(p), wifi_box, FALSE, FALSE, 0);
	wifi_none = sui_label("", "gs-body", .5, 56);
	gtk_widget_set_no_show_all(wifi_none, TRUE);
	gtk_widget_set_margin_top(wifi_none, 40);
	gtk_box_pack_start(GTK_BOX(p), wifi_none, FALSE, FALSE, 0);
	return p;
}

static void wifi_shown(void)
{
	wifi_scan();
	wifi_fill();
	if (station && !gtk_list_box_get_selected_row(GTK_LIST_BOX(wifi_list)) && nets && nets->len)
		gtk_widget_grab_focus(GTK_WIDGET(gtk_list_box_get_row_at_index(GTK_LIST_BOX(wifi_list), 0)));
	else if (station)
		focus_selected(wifi_list);
	if (!wifi_timer)
		wifi_timer = g_timeout_add_seconds(4, wifi_tick, NULL);
}

/* The second half shows Wi-Fi only when there's no connection yet. */
static gboolean wifi_wanted(void) { return system_mode || !online(); }

/* ===================================================================== */
/* The account (--system)                                                 */

static const double COLOURS[6][6] = {     /* the login window's circles: top and bottom colours */
	{.45, .82, .98, .05, .46, .93}, {.99, .72, .40, .93, .37, .16}, {.60, .88, .45, .18, .62, .30},
	{.86, .56, .90, .52, .22, .62}, {.99, .55, .58, .86, .16, .30}, {.99, .85, .42, .96, .62, .10}};

static GtkWidget *full_entry, *login_entry, *pw_entry, *pw2_entry, *acct_error, *face_btn, *face_area, *face_pop;
static gboolean login_by_hand;
static char *picture;               /* a picture file chosen for the account, or NULL: the circle and initial */
static char *acct_full, *acct_login, *acct_pw, *host;

static gboolean on_face_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	const char *file = u ? u : picture;
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w), r = MIN(W, H) / 2 - 2;
	cairo_arc(cr, W / 2, H / 2 + 1, r, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 0, 0, 0, .18);
	cairo_fill(cr);
	g_autoptr(GdkPixbuf) p = file ? gdk_pixbuf_new_from_file_at_scale(file, (int)(4 * r), (int)(4 * r), TRUE, NULL) : NULL;
	if (p) {
		cairo_save(cr);
		cairo_arc(cr, W / 2, H / 2, r, 0, 2 * G_PI);
		cairo_clip(cr);
		double pw = gdk_pixbuf_get_width(p), ph = gdk_pixbuf_get_height(p), k = 2 * r / MIN(pw, ph);
		cairo_translate(cr, W / 2 - pw * k / 2, H / 2 - ph * k / 2);
		cairo_scale(cr, k, k);
		gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		const char *n = full_entry ? gtk_entry_get_text(GTK_ENTRY(full_entry)) : "";
		gunichar first = n && *n && g_utf8_validate(n, -1, NULL) ? g_unichar_toupper(g_utf8_get_char(n)) : 0;
		const double *c = COLOURS[(first ? first : 'A') % 6];
		cairo_pattern_t *g = cairo_pattern_create_linear(0, H / 2 - r, 0, H / 2 + r);
		cairo_pattern_add_color_stop_rgb(g, 0, c[0], c[1], c[2]);
		cairo_pattern_add_color_stop_rgb(g, 1, c[3], c[4], c[5]);
		cairo_arc(cr, W / 2, H / 2, r, 0, 2 * G_PI);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
		char letter[8] = {0};
		if (first)
			g_unichar_to_utf8(first, letter);
		PangoLayout *l = gtk_widget_create_pango_layout(w, first ? letter : "");
		g_autofree char *font = g_strdup_printf("Inter Semi-Bold %dpx", (int)(r * .95));
		PangoFontDescription *fd = pango_font_description_from_string(font);
		pango_layout_set_font_description(l, fd);
		pango_font_description_free(fd);
		int tw, th;
		pango_layout_get_pixel_size(l, &tw, &th);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, W / 2 - tw / 2.0, H / 2 - th / 2.0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	cairo_new_path(cr);
	cairo_arc(cr, W / 2, H / 2, r - .75, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 1, 1, 1, .55);
	cairo_set_line_width(cr, 1.5);
	cairo_stroke(cr);
	return TRUE;
}

static void on_face_pick(GtkFlowBox *f, GtkFlowBoxChild *c, gpointer u)
{
	(void)f; (void)u;
	const char *file = g_object_get_data(G_OBJECT(c), "file");
	g_free(picture);
	picture = file ? g_strdup(file) : NULL;
	gtk_widget_queue_draw(face_area);
	gtk_popover_popdown(GTK_POPOVER(face_pop));
}

/* The pictures to choose from: the circle with the initial, then the Tasman photographs. */
static GPtrArray *wallpaper_files(void);

static void build_face_popover(void)
{
	face_pop = gtk_popover_new(face_btn);
	GtkWidget *grid = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(grid), GTK_SELECTION_NONE);
	gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(grid), TRUE);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(grid), 5);
	gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(grid), 5);
	gtk_container_set_border_width(GTK_CONTAINER(grid), 10);
	g_signal_connect(grid, "child-activated", G_CALLBACK(on_face_pick), NULL);
	g_autoptr(GPtrArray) files = wallpaper_files();
	for (int i = -1; i < (int)files->len && i < 9; i++) {
		char *thumb = NULL;
		if (i >= 0) {
			g_autofree char *base = g_path_get_basename(g_ptr_array_index(files, i)), *rel = g_build_filename("wallpapers", "thumbs", base, NULL);
			thumb = sui_data(rel);
			if (!g_file_test(thumb, G_FILE_TEST_EXISTS))
				g_free(thumb), thumb = g_strdup(g_ptr_array_index(files, i));
		}
		GtkWidget *d = gtk_drawing_area_new();
		gtk_widget_set_size_request(d, 52, 52);
		g_signal_connect_data(d, "draw", G_CALLBACK(on_face_draw), thumb ? g_strdup(thumb) : NULL, (GClosureNotify)(void (*)(void))g_free, 0);
		gtk_flow_box_insert(GTK_FLOW_BOX(grid), d, -1);
		g_object_set_data_full(G_OBJECT(gtk_widget_get_parent(d)), "file", thumb, g_free);
	}
	gtk_container_add(GTK_CONTAINER(face_pop), grid);
	gtk_widget_show_all(grid);
}

/* "Dylan Davies" -> "dylan" */
static char *login_from(const char *full)
{
	g_autofree char *ascii = g_str_to_ascii(full, NULL), *low = g_ascii_strdown(ascii, -1);
	GString *s = g_string_new(NULL);
	for (const char *c = low; *c && s->len < 31; c++) {
		if (g_ascii_isalnum(*c))
			g_string_append_c(s, *c);
		else if (*c == ' ' && s->len)
			break;
	}
	while (s->len && g_ascii_isdigit(s->str[0]))
		g_string_erase(s, 0, 1);
	return g_string_free(s, FALSE);
}

static void on_full_changed(GtkEditable *e, gpointer u)
{
	(void)e; (void)u;
	if (!login_by_hand) {
		g_autofree char *l = login_from(gtk_entry_get_text(GTK_ENTRY(full_entry)));
		g_signal_handlers_block_matched(login_entry, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, GINT_TO_POINTER(1));
		gtk_entry_set_text(GTK_ENTRY(login_entry), l);
		g_signal_handlers_unblock_matched(login_entry, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, GINT_TO_POINTER(1));
	}
	gtk_widget_queue_draw(face_area);
}

static void on_login_changed(GtkEditable *e, gpointer u)
{
	(void)e; (void)u;
	login_by_hand = TRUE;
}

static GtkWidget *form_row(GtkWidget *grid, int row, const char *caption, GtkWidget *entry, const char *placeholder)
{
	GtkWidget *l = sui_label(caption, "gs-body", 1, 0);
	gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
	if (placeholder)
		gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder);
	sui_class(entry, "gs-entry");
	gtk_widget_set_size_request(entry, 280, -1);
	gtk_grid_attach(GTK_GRID(grid), entry, 1, row, 1, 1);
	return entry;
}

static GtkWidget *build_account(void)
{
	GtkWidget *p = page_new(NULL, NULL, "Create a Computer Account",
				"Fill out the following to make your account. Its password also unlocks Passwords, "
				"where G4 Linux keeps your other passwords.");
	/* (no icon in the header: the picture is the page's) */
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 26);
	gtk_widget_set_halign(row, GTK_ALIGN_CENTER);
	GtkWidget *facecol = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	face_btn = gtk_button_new();
	sui_class(face_btn, "gs-plain");
	face_area = gtk_drawing_area_new();
	gtk_widget_set_size_request(face_area, 96, 96);
	g_signal_connect(face_area, "draw", G_CALLBACK(on_face_draw), NULL);
	gtk_container_add(GTK_CONTAINER(face_btn), face_area);
	g_signal_connect_swapped(face_btn, "clicked", G_CALLBACK(gtk_popover_popup), NULL);
	gtk_box_pack_start(GTK_BOX(facecol), face_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(facecol), sui_label("Click to choose", "gs-small", .5, 0), FALSE, FALSE, 0);
	gtk_widget_set_valign(facecol, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(row), facecol, FALSE, FALSE, 0);
	build_face_popover();
	g_signal_handlers_disconnect_by_func(face_btn, G_CALLBACK(gtk_popover_popup), NULL);
	g_signal_connect_swapped(face_btn, "clicked", G_CALLBACK(gtk_popover_popup), face_pop);

	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
	full_entry = form_row(grid, 0, "Full name:", gtk_entry_new(), "Your name");
	login_entry = form_row(grid, 1, "Account name:", gtk_entry_new(), NULL);
	gtk_entry_set_max_length(GTK_ENTRY(login_entry), 32);
	GtkWidget *hint = sui_label("Your login, and the name of your home folder.", "gs-small", 0, 40);
	gtk_grid_attach(GTK_GRID(grid), hint, 1, 2, 1, 1);
	pw_entry = form_row(grid, 3, "Password:", gtk_entry_new(), "Required");
	pw2_entry = form_row(grid, 4, "Verify:", gtk_entry_new(), "Type it again");
	gtk_entry_set_max_length(GTK_ENTRY(pw_entry), 255);       /* (what a login takes) */
	gtk_entry_set_max_length(GTK_ENTRY(pw2_entry), 255);
	gtk_entry_set_visibility(GTK_ENTRY(pw_entry), FALSE);
	gtk_entry_set_visibility(GTK_ENTRY(pw2_entry), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(pw_entry), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_input_purpose(GTK_ENTRY(pw2_entry), GTK_INPUT_PURPOSE_PASSWORD);
	g_signal_connect(full_entry, "changed", G_CALLBACK(on_full_changed), NULL);
	g_signal_connect(login_entry, "changed", G_CALLBACK(on_login_changed), GINT_TO_POINTER(1));
	g_signal_connect_swapped(pw2_entry, "activate", G_CALLBACK(next_page), NULL);
	gtk_box_pack_start(GTK_BOX(row), grid, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p), row, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p),
			   sui_label("This account administers the Mac: its password is asked for before changes to the system.",
				     "gs-note", .5, 66), FALSE, FALSE, 8);
	acct_error = error_label();
	gtk_box_pack_start(GTK_BOX(p), acct_error, FALSE, FALSE, 0);
	return p;
}

static void account_shown(void)
{
	gtk_widget_grab_focus(full_entry);
}

static gboolean account_leave(void)
{
	const char *full = gtk_entry_get_text(GTK_ENTRY(full_entry)), *login = gtk_entry_get_text(GTK_ENTRY(login_entry));
	const char *pw = gtk_entry_get_text(GTK_ENTRY(pw_entry)), *pw2 = gtk_entry_get_text(GTK_ENTRY(pw2_entry));
	g_autofree char *f = g_strstrip(g_strdup(full));
	const char *why = NULL;
	gboolean ok_login = g_regex_match_simple("^[a-z_][a-z0-9_-]{0,31}$", login, 0, 0);
	if (!*f)
		why = "Type your name.", gtk_widget_grab_focus(full_entry);
	else if (strchr(f, ':') || strchr(f, ','))
		why = "Your name can't have a colon or a comma in it.";
	else if (!ok_login)
		why = "Use lower-case letters and digits for the account name, starting with a letter.", gtk_widget_grab_focus(login_entry);
	else if (!strcmp(login, "root") || !strcmp(login, "live") || (!dry && getpwnam(login)))
		why = "That account name is taken: choose another.", gtk_widget_grab_focus(login_entry);
	else if (strlen(pw) < 4)
		why = "Choose a password of at least 4 characters.", gtk_widget_grab_focus(pw_entry);
	else if (strcmp(pw, pw2))
		why = "The two passwords are different. Type them again.", gtk_widget_grab_focus(pw2_entry);
	show_error(acct_error, why);
	if (why)
		return FALSE;
	g_free(acct_full), acct_full = g_steal_pointer(&f);
	g_free(acct_login), acct_login = g_strdup(login);
	if (acct_pw)
		explicit_bzero(acct_pw, strlen(acct_pw)), g_free(acct_pw);
	acct_pw = g_strdup(pw);
	/* the computer's name: "dylans-powerbook" */
	g_autofree char *first = login_from(acct_full), *kind = g_ascii_strdown(sui_machine()->kind, -1);
	g_strdelimit(kind, " ", '-');
	g_free(host);
	host = *first ? g_strdup_printf("%ss-%s", first, kind) : g_strdup(kind);
	if (strlen(host) > 63)
		host[63] = 0;
	return TRUE;
}

/* ===================================================================== */
/* Setting up: the account, its keychain, the keyboard, time and region   */

static GtkWidget *making_spinner, *making_label, *making_error, *making_retry;
static gboolean making_busy, made;

/* A square from the middle of the picture, 256 pixels, as PNG. */
static gboolean face_png(const char *file, char **out, gsize *len)
{
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file(file, NULL);
	if (!p)
		return FALSE;
	int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), s = MIN(w, h);
	g_autoptr(GdkPixbuf) sq = gdk_pixbuf_new_subpixbuf(p, (w - s) / 2, (h - s) / 2, s, s);
	g_autoptr(GdkPixbuf) small = gdk_pixbuf_scale_simple(sq, 256, 256, GDK_INTERP_HYPER);
	return gdk_pixbuf_save_to_buffer(small, out, len, "png", NULL, NULL);
}

static gboolean write_as(const char *path, const char *data, gsize len, mode_t mode, uid_t uid, gid_t gid)
{
	if (dry) {
		g_printerr("would write %s (%zu bytes, %o, %d:%d)\n", path, len, mode, (int)uid, (int)gid);
		return TRUE;
	}
	g_autofree char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0755);
	if (!g_file_set_contents(path, data, (gssize)len, NULL))
		return FALSE;
	return chmod(path, mode) == 0 && chown(path, uid, gid) == 0;
}

/* In the keychain service's child, before it starts: the person, and no one else (only
 * system calls here: it runs between fork and exec). */
typedef struct {
	uid_t uid;
	gid_t gid;
} Ids;

static void become(gpointer u)
{
	const Ids *ids = u;
	if (setgroups(1, &ids->gid) != 0 || setgid(ids->gid) != 0 || setuid(ids->uid) != 0 || setuid(0) == 0)
		_exit(127);
}

/* The login keychain, made now from the account's password: g4-keychaind --login, as the
 * person, the password on a pipe; "ready (unlocked)" means it's made. The login window
 * unlocks it with the same password from then on. */
static gboolean make_keychain(const struct passwd *pw, const char *password, char **err)
{
	if (dry) {
		g_printerr("would make the keychain of %s with g4-keychaind --login\n", pw->pw_name);
		return TRUE;
	}
	if (!g_file_test(KEYCHAIND, G_FILE_TEST_IS_EXECUTABLE))
		return TRUE;        /* (no keychain on this system: g4-dm makes it at the first login if it comes) */
	char rt[] = "/run/g4-setup-kc.XXXXXX";
	if (!mkdtemp(rt) || chown(rt, pw->pw_uid, pw->pw_gid) != 0 || chmod(rt, 0700) != 0) {
		*err = g_strdup("Couldn't make a folder for your login passwords' service.");
		return FALSE;
	}
	g_autofree char *home = g_strdup_printf("HOME=%s", pw->pw_dir), *xrt = g_strdup_printf("XDG_RUNTIME_DIR=%s", rt);
	g_autofree char *user = g_strdup_printf("USER=%s", pw->pw_name);
	const char *argv[] = {KEYCHAIND, "--login", NULL};
	const char *envp[] = {home, xrt, user, "PATH=/usr/bin:/bin", NULL};
	g_autoptr(GSubprocessLauncher) l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE |
								      G_SUBPROCESS_FLAGS_STDOUT_SILENCE);
	g_subprocess_launcher_set_environ(l, (char **)envp);
	g_subprocess_launcher_set_cwd(l, pw->pw_dir);
	static Ids ids;
	ids.uid = pw->pw_uid;
	ids.gid = pw->pw_gid;
	g_subprocess_launcher_set_child_setup(l, become, &ids, NULL);
	g_autoptr(GError) e = NULL;
	g_autoptr(GSubprocess) p = g_subprocess_launcher_spawnv(l, argv, &e);
	gboolean ok = FALSE;
	if (p) {
		GOutputStream *in = g_subprocess_get_stdin_pipe(p);
		g_output_stream_write_all(in, password, strlen(password), NULL, NULL, NULL);
		g_output_stream_close(in, NULL, NULL);
		g_autoptr(GDataInputStream) er = g_data_input_stream_new(g_subprocess_get_stderr_pipe(p));
		for (int i = 0; i < 50; i++) {
			g_autofree char *line = g_data_input_stream_read_line_utf8(er, NULL, NULL, NULL);
			if (!line)
				break;
			g_printerr("%s\n", line);
			if (strstr(line, "ready (")) {
				ok = strstr(line, "ready (unlocked)") != NULL;
				break;
			}
		}
		g_subprocess_send_signal(p, SIGTERM);
		g_subprocess_wait(p, NULL, NULL);
	}
	g_autofree char *sock = g_build_filename(rt, "g4-keychain", NULL);
	g_unlink(sock);
	g_rmdir(rt);
	if (!ok)
		*err = g_strdup("Your login passwords couldn't be set up. The login window sets them up at your first login instead.");
	return ok;
}

/* Is this locale compiled (locale -a: "en_AU.utf8")? If not, compile it (locale-gen). */
static gboolean have_locale(const char *name)
{
	g_autofree char *out = NULL;
	if (!g_spawn_command_line_sync("locale -a", &out, NULL, NULL, NULL) || !out)
		return FALSE;
	g_autofree char *base = g_strndup(name, strcspn(name, "."));
	g_autofree char *want = g_strdup_printf("%s.utf8", base);
	g_auto(GStrv) lines = g_strsplit(out, "\n", -1);
	return g_strv_contains((const char *const *)lines, want);
}

static gboolean ensure_locale(const char *name)
{
	if (dry) {
		g_printerr("would make sure the locale %s is there\n", name);
		return TRUE;
	}
	if (have_locale(name))
		return TRUE;
	g_autofree char *gen = NULL;
	g_file_get_contents("/etc/locale.gen", &gen, NULL, NULL);
	g_autofree char *line = g_strdup_printf("%s UTF-8", name);
	if (!gen || !strstr(gen, line)) {
		g_autofree char *more = g_strdup_printf("%s%s%s\n", gen ? gen : "", gen && *gen && gen[strlen(gen) - 1] != '\n' ? "\n" : "", line);
		g_file_set_contents("/etc/locale.gen", more, -1, NULL);
	}
	const char *argv[] = {"locale-gen", "--quiet", NULL};
	return run(argv, NULL, NULL) && have_locale(name);
}

static gboolean say_idle(gpointer u)
{
	char *s = u;
	gtk_label_set_text(GTK_LABEL(making_label), s);
	g_free(s);
	return G_SOURCE_REMOVE;
}
/* Each step's words, from the worker to the card (in a dry run, slowly enough to see). */
static void SAY(const char *s)
{
	g_idle_add(say_idle, g_strdup(s));
	if (dry)
		g_usleep(1200 * 1000);
}

static gboolean make_steps(char **errp)
{
#define err (*errp)
	const Country *r = &REGIONS[region];
	const Layout *k = &LAYOUTS[layout];

	SAY("Setting the keyboard, time zone and computer name…");
	const char *set[] = {G4_SETUP, "--keyboard", k->id, "--timezone", zone ? zone : r->zone, "--hostname", host, NULL};
	if (!run(set, NULL, &err))
		return FALSE;

	SAY("Setting how dates, times and money are written…");
	const char *lang = r->lang, *formats = r->formats;
	if (!ensure_locale(lang))
		lang = "en_GB.UTF-8";
	if (formats && !ensure_locale(formats))
		formats = NULL;
	g_autofree char *base = g_strndup(lang, strcspn(lang, "."));
	g_autoptr(GString) env = g_string_new("# Written by the Setup Assistant (the Country or Region you chose).\n");
	g_string_append_printf(env, "LANG=\"%s\"\nLC_COLLATE=\"C.UTF-8\"\nLANGUAGE=\"%s:en_GB:en\"\n", lang, base);
	if (formats)
		g_string_append_printf(env, "LC_TIME=\"%s\"\nLC_MONETARY=\"%s\"\nLC_PAPER=\"%s\"\nLC_MEASUREMENT=\"%s\"\n",
				       formats, formats, formats, formats);
	g_autofree char *envfile = sui_sys("/etc/env.d/02locale");
	if (dry)
		g_printerr("would write %s:\n%s", envfile, env->str);
	else if (!g_file_set_contents(envfile, env->str, -1, NULL)) {
		err = g_strdup("Couldn't write the language's settings.");
		return FALSE;
	}
	const char *envupd[] = {"env-update", NULL};
	run(envupd, NULL, NULL);

	SAY("Making your account…");
	GString *groups = g_string_new(NULL);
	const char *want[] = {"wheel", "users", "audio", "video", "cdrom", "usb", "input", "plugdev", "netdev"};
	for (guint i = 0; i < G_N_ELEMENTS(want); i++)
		if (dry || getgrnam(want[i]))
			g_string_append_printf(groups, "%s%s", groups->len ? "," : "", want[i]);
	g_autofree char *gl = g_string_free(groups, FALSE);
	const char *add[] = {"useradd", "-m", "-c", acct_full, "-G", gl, "-s", "/bin/bash", acct_login, NULL};
	/* (made already, by a try that stopped later on: the rest is done again) */
	if ((dry || !getpwnam(acct_login)) && !run(add, NULL, &err))
		return FALSE;
	g_autofree char *pwline = g_strdup_printf("%s:%s\n", acct_login, acct_pw), *rootline = g_strdup_printf("root:%s\n", acct_pw);
	const char *chpw[] = {"chpasswd", NULL};
	gboolean pw_ok = run(chpw, pwline, &err);
	/* The administrator (root) gets the same password, as the installer gives it: anything
	 * that asks for root's password finds one the Mac's owner knows. */
	pw_ok = pw_ok && run(chpw, rootline, &err);
	explicit_bzero(pwline, strlen(pwline));
	explicit_bzero(rootline, strlen(rootline));
	if (!pw_ok)
		return FALSE;

	struct passwd fake = {.pw_name = acct_login, .pw_uid = 1000, .pw_gid = 1000, .pw_dir = (char *)"/home/test"};
	struct passwd *pw = dry ? &fake : getpwnam(acct_login);
	if (!pw) {
		err = g_strdup("The account was made, but can't be found.");
		return FALSE;
	}
	g_autofree char *home = g_strdup(pw->pw_dir);
	uid_t uid = pw->pw_uid;
	gid_t gid = pw->pw_gid;
	if (picture) {
		g_autofree char *png = NULL;
		gsize len = 0;
		if (face_png(picture, &png, &len)) {
			g_autofree char *face = g_build_filename(home, ".face", NULL);
			g_autofree char *login_copy = g_strdup_printf("/var/lib/g4linux/pictures/%s.png", acct_login);
			write_as(face, png, len, 0644, uid, gid);
			/* the login window's copy (it can't read home folders) */
			write_as(login_copy, png, len, 0644, 0, 0);
		}
	}
	/* The second half, after the welcome film at the first login. */
	g_autofree char *marker = g_build_filename(home, ".config", "g4linux", "setup-user", NULL);
	const char *mk = "# The Setup Assistant runs after the welcome film until this goes.\n";
	if (!dry) {
		g_autofree char *cfg = g_build_filename(home, ".config", NULL), *g4 = g_build_filename(cfg, "g4linux", NULL);
		g_mkdir_with_parents(g4, 0755);
		if (chown(cfg, uid, gid) != 0 || chown(g4, uid, gid) != 0)
			g_printerr("g4-setup-assistant: couldn't give %s its settings folder\n", acct_login);
	}
	write_as(marker, mk, strlen(mk), 0644, uid, gid);

	SAY("Setting up your login passwords…");
	g_autofree char *kc_err = NULL;
	if (!make_keychain(pw, acct_pw, &kc_err))
		g_printerr("g4-setup-assistant: %s\n", kc_err);     /* (not fatal: g4-dm makes it at login) */

	/* Done: the login window from now on. */
	g_autofree char *pending = sui_sys(PENDING), *link = sui_sys("/etc/runlevels/default/g4-setup-assistant");
	if (dry)
		g_printerr("would remove %s and %s\n", pending, link);
	else {
		g_unlink(pending);
		g_unlink(link);
	}
	return TRUE;
#undef err
}

static void make_all(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src; (void)data; (void)c;
	char *err = NULL;
	if (make_steps(&err))
		g_task_return_boolean(t, TRUE);
	else
		g_task_return_new_error(t, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", err ? err : "Something went wrong.");
	g_free(err);
}


static void on_made(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)src; (void)u;
	g_autoptr(GError) e = NULL;
	making_busy = FALSE;
	gtk_spinner_stop(GTK_SPINNER(making_spinner));
	if (!g_task_propagate_boolean(G_TASK(res), &e)) {
		gtk_label_set_text(GTK_LABEL(making_label), "Your account couldn't be made.");
		show_error(making_error, e->message);
		gtk_widget_show(making_retry);
		return;
	}
	made = TRUE;
	next_page();
}

static void make_start(void)
{
	if (making_busy || made)
		return;
	making_busy = TRUE;
	show_error(making_error, NULL);
	gtk_widget_hide(making_retry);
	gtk_spinner_start(GTK_SPINNER(making_spinner));
	GTask *t = g_task_new(NULL, NULL, on_made, NULL);
	g_task_run_in_thread(t, make_all);
	g_object_unref(t);
}

static GtkWidget *build_making(void)
{
	const char *kind = sui_machine()->kind;
	g_autofree char *title = g_strdup_printf("Setting Up Your %s", kind);
	GtkWidget *p = page_new(NULL, NULL, title, NULL);
	gtk_widget_set_valign(p, GTK_ALIGN_CENTER);
	gtk_widget_set_vexpand(p, TRUE);
	making_spinner = gtk_spinner_new();
	gtk_widget_set_size_request(making_spinner, 40, 40);
	gtk_box_pack_start(GTK_BOX(p), making_spinner, FALSE, FALSE, 10);
	making_label = sui_label("", "gs-subtitle", .5, 60);
	gtk_box_pack_start(GTK_BOX(p), making_label, FALSE, FALSE, 0);
	making_error = error_label();
	gtk_box_pack_start(GTK_BOX(p), making_error, FALSE, FALSE, 0);
	making_retry = sui_button("Try Again", NULL, G_CALLBACK(make_start), NULL);
	gtk_widget_set_halign(making_retry, GTK_ALIGN_CENTER);
	gtk_widget_set_no_show_all(making_retry, TRUE);
	gtk_box_pack_start(GTK_BOX(p), making_retry, FALSE, FALSE, 0);
	return p;
}

static void making_shown(void)
{
	make_start();
}

/* ===================================================================== */
/* Ready (--system): over to the login window                            */

static GtkWidget *build_ready(void)
{
	const char *kind = sui_machine()->kind;
	g_autoptr(GdkPixbuf) logo = sui_logo(110);
	g_autofree char *title = g_strdup_printf("Your %s Is Ready", kind);
	GtkWidget *p = page_new(NULL, logo, title,
				"G4 Linux welcomes you next, then helps you choose how it looks.");
	gtk_widget_set_valign(p, GTK_ALIGN_CENTER);
	gtk_widget_set_vexpand(p, TRUE);
	return p;
}

/* ===================================================================== */
/* Appearance (the second half)                                           */

static const struct {
	const char *id, *name;
	unsigned light, dark;
} ACCENTS[] = {
	{"blue", "Blue", 0x007aff, 0x0a84ff}, {"purple", "Purple", 0x953d96, 0xa550a7}, {"pink", "Pink", 0xf74f9e, 0xf74f9e},
	{"red", "Red", 0xe0383e, 0xff5257}, {"orange", "Orange", 0xf7821b, 0xf7821b}, {"yellow", "Yellow", 0xffc600, 0xffc600},
	{"green", "Green", 0x62ba46, 0x62ba46}, {"graphite", "Graphite", 0x989898, 0x8c8c8c},
};
#define N_ACCENTS ((int)G_N_ELEMENTS(ACCENTS))

static int mode = 0, accent = 0;     /* mode: 0 light, 1 dark, 2 auto */
static GtkWidget *mode_tile[3], *accent_dot[N_ACCENTS], *accent_name;

static void rgb(cairo_t *cr, unsigned c, double a)
{
	cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
}

static char *config_file(const char *name)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", name, NULL);
}

/* ~/.config/g4linux/appearance, as System Settings' General pane writes it: g4-settingsd
 * sees it change and every window follows at once, this one too. */
static void appearance_save(void)
{
	g_autofree char *f = config_file("appearance"), *dir = g_path_get_dirname(f);
	g_autofree char *text = g_strdup_printf("# Light, Dark or Auto, and the accent: System Settings' General pane writes this.\n"
						"mode=%s\naccent=%s\nhighlight=accent\n",
						mode == 1 ? "dark" : mode == 2 ? "auto" : "light", ACCENTS[accent].id);
	g_mkdir_with_parents(dir, 0755);
	g_file_set_contents(f, text, -1, NULL);
}

static void appearance_load(void)
{
	g_autofree char *f = config_file("appearance"), *text = NULL;
	if (!g_file_get_contents(f, &text, NULL, NULL))
		return;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (char **l = lines; *l; l++) {
		if (g_str_has_prefix(*l, "mode="))
			mode = !strcmp(*l + 5, "dark") ? 1 : !strcmp(*l + 5, "auto") ? 2 : 0;
		else if (g_str_has_prefix(*l, "accent="))
			for (int i = 0; i < N_ACCENTS; i++)
				if (!strcmp(*l + 7, ACCENTS[i].id))
					accent = i;
	}
}

/* A small desktop with a window on it, light or dark (or half and half, for Auto). */
static void mock(cairo_t *cr, double x0, double w, double h, gboolean dark)
{
	unsigned acc = dark ? ACCENTS[accent].dark : ACCENTS[accent].light;
	cairo_save(cr);
	cairo_rectangle(cr, x0, 0, w, h);
	cairo_clip(cr);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, h);
	cairo_pattern_add_color_stop_rgb(g, 0, dark ? .16 : .55, dark ? .22 : .66, dark ? .36 : .82);
	cairo_pattern_add_color_stop_rgb(g, 1, dark ? .10 : .32, dark ? .13 : .42, dark ? .22 : .58);
	cairo_set_source(cr, g);
	cairo_paint(cr);
	cairo_pattern_destroy(g);
	rgb(cr, dark ? 0x1e1e20 : 0xf2f2f4, .92);
	cairo_rectangle(cr, 0, 0, 200, 9);
	cairo_fill(cr);
	double wx = 18, wy = 24, ww = 124, wh = 72;
	sui_rounded(cr, wx, wy, ww, wh, 4);
	rgb(cr, dark ? 0x323234 : 0xececec, 1);
	cairo_fill(cr);
	rgb(cr, dark ? 0x3d3d40 : 0xdcdcdf, 1);
	cairo_rectangle(cr, wx, wy, ww, 13);
	cairo_fill(cr);
	unsigned lights[3] = {0xff5f57, 0xfebc2e, 0x28c840};
	for (int i = 0; i < 3; i++) {
		rgb(cr, lights[i], 1);
		cairo_arc(cr, wx + 7 + i * 7, wy + 6.5, 2.4, 0, 2 * G_PI);
		cairo_fill(cr);
	}
	rgb(cr, dark ? 0x1e1e1f : 0xffffff, 1);
	cairo_rectangle(cr, wx + 40, wy + 13, ww - 40, wh - 13);
	cairo_fill(cr);
	rgb(cr, acc, 1);
	sui_rounded(cr, wx + 3, wy + 19, 34, 7, 2);
	cairo_fill(cr);
	rgb(cr, dark ? 0x5a5a5e : 0xc8c8cc, 1);
	for (int i = 0; i < 4; i++) {
		cairo_rectangle(cr, wx + 46, wy + 21 + i * 11, 60 - i * 10, 4);
		cairo_fill(cr);
	}
	rgb(cr, acc, 1);
	sui_rounded(cr, wx + ww - 36, wy + wh - 14, 30, 9, 3);
	cairo_fill(cr);
	cairo_restore(cr);
}

static gboolean on_mode_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	int m = GPOINTER_TO_INT(u);
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	double pw = 160, ph = 108, x = (W - pw) / 2, y = 4;
	cairo_save(cr);
	cairo_translate(cr, x, y);
	sui_rounded(cr, 0, 0, pw, ph, 7);
	cairo_clip(cr);
	if (m == 2) {
		mock(cr, 0, pw / 2, ph, FALSE);
		mock(cr, pw / 2, pw / 2, ph, TRUE);
	} else {
		mock(cr, 0, pw, ph, m == 1);
	}
	cairo_restore(cr);
	if (m == mode) {
		sui_rounded(cr, x - 3.5, y - 3.5, pw + 7, ph + 7, 9);
		rgb(cr, ACCENTS[accent].light, 1);
		cairo_set_line_width(cr, 3);
		cairo_stroke(cr);
	} else {
		sui_rounded(cr, x - .5, y - .5, pw + 1, ph + 1, 7);
		cairo_set_source_rgba(cr, 0, 0, 0, .18);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	}
	(void)H;
	return TRUE;
}

static gboolean on_accent_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	int i = GPOINTER_TO_INT(u);
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	cairo_arc(cr, W / 2, H / 2, 9, 0, 2 * G_PI);
	rgb(cr, ACCENTS[i].light, 1);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .15);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	if (i == accent) {
		cairo_arc(cr, W / 2, H / 2, 3.2, 0, 2 * G_PI);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill(cr);
	}
	return TRUE;
}

static void appearance_redraw(void)
{
	for (int i = 0; i < 3; i++)
		gtk_widget_queue_draw(mode_tile[i]);
	for (int i = 0; i < N_ACCENTS; i++)
		gtk_widget_queue_draw(accent_dot[i]);
	gtk_label_set_text(GTK_LABEL(accent_name), ACCENTS[accent].name);
}

static void on_mode(GtkButton *b, gpointer u)
{
	(void)b;
	mode = GPOINTER_TO_INT(u);
	appearance_save();
	appearance_redraw();
}

static void on_accent(GtkButton *b, gpointer u)
{
	(void)b;
	accent = GPOINTER_TO_INT(u);
	appearance_save();
	appearance_redraw();
}

static GtkWidget *build_appearance(void)
{
	appearance_load();
	GtkWidget *p = page_new("preferences-desktop-theme", NULL, "Choose Your Look",
				"Select an appearance to see how it looks. You can change it later in System Settings.");
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
	gtk_widget_set_halign(row, GTK_ALIGN_CENTER);
	const char *names[3] = {"Light", "Dark", "Auto"};
	for (int i = 0; i < 3; i++) {
		GtkWidget *b = gtk_button_new();
		sui_class(b, "gs-plain");
		GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
		mode_tile[i] = gtk_drawing_area_new();
		gtk_widget_set_size_request(mode_tile[i], 172, 118);
		g_signal_connect(mode_tile[i], "draw", G_CALLBACK(on_mode_draw), GINT_TO_POINTER(i));
		gtk_box_pack_start(GTK_BOX(col), mode_tile[i], FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(col), sui_label(names[i], "gs-body", .5, 0), FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(b), col);
		g_signal_connect(b, "clicked", G_CALLBACK(on_mode), GINT_TO_POINTER(i));
		gtk_widget_set_focus_on_click(b, FALSE);      /* (Return still means Continue) */
		gtk_box_pack_start(GTK_BOX(row), b, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(p), row, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(p), sui_label("Auto is Light by day and Dark from sunset, where you are.", "gs-note", .5, 60),
			   FALSE, FALSE, 0);
	GtkWidget *acc = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	gtk_widget_set_halign(acc, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(acc, 16);
	gtk_box_pack_start(GTK_BOX(acc), sui_label("Accent colour:", "gs-body", 1, 0), FALSE, FALSE, 8);
	for (int i = 0; i < N_ACCENTS; i++) {
		GtkWidget *b = gtk_button_new();
		sui_class(b, "gs-plain");
		accent_dot[i] = gtk_drawing_area_new();
		gtk_widget_set_size_request(accent_dot[i], 26, 26);
		g_signal_connect(accent_dot[i], "draw", G_CALLBACK(on_accent_draw), GINT_TO_POINTER(i));
		gtk_container_add(GTK_CONTAINER(b), accent_dot[i]);
		gtk_widget_set_tooltip_text(b, ACCENTS[i].name);
		g_signal_connect(b, "clicked", G_CALLBACK(on_accent), GINT_TO_POINTER(i));
		gtk_widget_set_focus_on_click(b, FALSE);
		gtk_box_pack_start(GTK_BOX(acc), b, FALSE, FALSE, 0);
	}
	accent_name = sui_label(ACCENTS[accent].name, "gs-note", 0, 0);
	gtk_widget_set_size_request(accent_name, 70, -1);
	gtk_box_pack_start(GTK_BOX(acc), accent_name, FALSE, FALSE, 8);
	gtk_box_pack_start(GTK_BOX(p), acc, FALSE, FALSE, 0);
	return p;
}

/* ===================================================================== */
/* The wallpaper (the second half)                                        */

typedef struct {
	char *place, *photographer, *licence;
} Credit;

static GHashTable *credits;          /* file name -> Credit */
static GPtrArray *credit_order;
static GtkWidget *wall_flow, *wall_credit;
static char *wallpaper;              /* the one chosen */

/* A table cell's words, without Markdown's links: "[CC BY 2.0](https://...)" -> "CC BY 2.0" */
static char *cell_words(const char *cell)
{
	GString *s = g_string_new(NULL);
	for (const char *c = cell; *c; c++) {
		if (*c == '[')
			continue;
		if (*c == ']' && c[1] == '(') {
			const char *close = strchr(c, ')');
			if (close) {
				c = close;
				continue;
			}
		}
		g_string_append_c(s, *c);
	}
	return g_strstrip(g_string_free(s, FALSE));
}

static void credits_load(void)
{
	if (credits)
		return;
	credits = g_hash_table_new(g_str_hash, g_str_equal);
	credit_order = g_ptr_array_new();
	g_autofree char *path = sui_data("wallpapers/CREDITS.md"), *text = NULL;
	if (!g_file_get_contents(path, &text, NULL, NULL) || !g_utf8_validate(text, -1, NULL))
		return;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (char **l = lines; *l; l++) {
		if (!g_str_has_prefix(*l, "| `"))
			continue;
		g_auto(GStrv) cell = g_strsplit(*l, "|", -1);
		if (g_strv_length(cell) < 6)
			continue;
		const char *a = strchr(cell[1], '`'), *b = a ? strchr(a + 1, '`') : NULL;
		char *name = a && b && b > a + 1 ? g_strndup(a + 1, b - a - 1) : NULL;
		if (!name || strchr(name, '/') || g_hash_table_contains(credits, name)) {
			g_free(name);
			continue;
		}
		Credit *c = g_new0(Credit, 1);
		c->place = cell_words(cell[2]);
		c->photographer = cell_words(cell[3]);
		c->licence = cell_words(cell[4]);
		char *note = strstr(c->licence, " (");
		if (note)
			*note = 0;
		g_ptr_array_add(credit_order, name);
		g_hash_table_insert(credits, name, c);
	}
}

/* G4 Linux's own wallpapers: the default first, then the photographs as CREDITS.md lists
 * them, then AltiVec and Tasman (G4 Linux's own drawings). */
static GPtrArray *wallpaper_files(void)
{
	credits_load();
	GPtrArray *f = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *dflt = sui_default_wallpaper();
	if (g_file_test(dflt, G_FILE_TEST_EXISTS))
		g_ptr_array_add(f, g_strdup(dflt));
	g_autofree char *dflt_base = g_path_get_basename(dflt);
	for (guint i = 0; i < credit_order->len; i++) {
		const char *n = g_ptr_array_index(credit_order, i);
		g_autofree char *rel = g_build_filename("wallpapers", n, NULL);
		char *p = sui_data(rel);
		if (strcmp(n, dflt_base) && g_file_test(p, G_FILE_TEST_EXISTS))
			g_ptr_array_add(f, p);
		else
			g_free(p);
	}
	const char *ours[] = {"wallpapers/AltiVec.jpg", "wallpapers/tasman.jpg"};
	for (guint i = 0; i < G_N_ELEMENTS(ours); i++) {
		char *p = sui_data(ours[i]);
		if (g_file_test(p, G_FILE_TEST_EXISTS) && strcmp(p, dflt))
			g_ptr_array_add(f, p);
		else
			g_free(p);
	}
	return f;
}

static void backdrop_from(const char *file);

static void wall_credit_update(void)
{
	g_autofree char *base = wallpaper ? g_path_get_basename(wallpaper) : NULL;
	Credit *c = base ? g_hash_table_lookup(credits, base) : NULL;
	g_autofree char *s = c ? g_markup_printf_escaped("<b>%s</b>\nPhotograph by %s · %s", c->place, c->photographer, c->licence)
			       : base && !strcmp(base, "AltiVec.jpg") ? g_strdup("<b>AltiVec</b>\nG4 Linux's own, after the G4's vector engine")
			       : base && !strcmp(base, "tasman.jpg") ? g_strdup("<b>Tasman</b>\nG4 Linux's own")
			       : g_strdup("");
	gtk_label_set_markup(GTK_LABEL(wall_credit), s);
}

/* The menu bar (g4-shell) changes the wallpaper when _G4_WALLPAPER on the root window
 * does (System Settings asks the same way); the file notes it for later logins. */
static void wallpaper_set(const char *file)
{
	g_free(wallpaper);
	wallpaper = g_strdup(file);
	if (!system_mode) {
		GdkDisplay *gd = gdk_display_get_default();
		if (GDK_IS_X11_DISPLAY(gd)) {
			Display *d = GDK_DISPLAY_XDISPLAY(gd);
			XChangeProperty(d, DefaultRootWindow(d), XInternAtom(d, "_G4_WALLPAPER", False), XA_STRING, 8, PropModeReplace,
					(const unsigned char *)file, (int)strlen(file));
			XFlush(d);
		}
		g_autofree char *f = config_file("wallpaper"), *dir = g_path_get_dirname(f);
		g_mkdir_with_parents(dir, 0755);
		g_file_set_contents(f, file, -1, NULL);
	}
	wall_credit_update();
	backdrop_from(file);
}

static void on_wall_selected(GtkFlowBox *f, gpointer u)
{
	(void)u;
	GList *sel = gtk_flow_box_get_selected_children(f);
	const char *file = sel ? g_object_get_data(G_OBJECT(sel->data), "file") : NULL;
	if (file && g_strcmp0(file, wallpaper))
		wallpaper_set(file);
	g_list_free(sel);
}

static GtkWidget *build_wallpaper(void)
{
	GtkWidget *p = page_new("preferences-desktop-wallpaper", NULL, "Choose Your Desktop Picture",
				"Photographs of the Tasman, where G4 Linux 27 takes its name.");
	wall_flow = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(wall_flow), GTK_SELECTION_SINGLE);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(wall_flow), 4);
	gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(wall_flow), 4);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(wall_flow), TRUE);
	/* a click chooses; Return or a double-click goes on */
	gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(wall_flow), FALSE);
	g_signal_connect_swapped(wall_flow, "child-activated", G_CALLBACK(next_page), NULL);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(wall_flow), 4);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(wall_flow), 4);
	gtk_widget_set_halign(wall_flow, GTK_ALIGN_CENTER);
	g_autoptr(GPtrArray) files = wallpaper_files();
	g_autofree char *now_file = config_file("wallpaper"), *now = NULL;
	if (g_file_get_contents(now_file, &now, NULL, NULL))
		g_strstrip(now);
	GtkFlowBoxChild *select = NULL;
	for (guint i = 0; i < files->len && i < 12; i++) {
		const char *file = g_ptr_array_index(files, i);
		g_autofree char *base = g_path_get_basename(file), *rel = g_build_filename("wallpapers", "thumbs", base, NULL), *thumb = sui_data(rel);
		g_autoptr(GdkPixbuf) pic = gdk_pixbuf_new_from_file_at_scale(g_file_test(thumb, G_FILE_TEST_EXISTS) ? thumb : file, 112, 84, FALSE, NULL);
		GtkWidget *img = pic ? gtk_image_new_from_pixbuf(pic) : gtk_label_new(base);
		gtk_widget_set_size_request(img, 112, 84);
		gtk_flow_box_insert(GTK_FLOW_BOX(wall_flow), img, -1);
		GtkWidget *child = gtk_widget_get_parent(img);
		g_object_set_data_full(G_OBJECT(child), "file", g_strdup(file), g_free);
		if ((now && !strcmp(now, file)) || (!now && i == 0))
			select = GTK_FLOW_BOX_CHILD(child);
	}
	gtk_box_pack_start(GTK_BOX(p), wall_flow, FALSE, FALSE, 0);
	wall_credit = sui_label("", "gs-note", .5, 70);
	gtk_box_pack_start(GTK_BOX(p), wall_credit, FALSE, FALSE, 4);
	if (select) {
		gtk_flow_box_select_child(GTK_FLOW_BOX(wall_flow), select);
		g_free(wallpaper);
		wallpaper = g_strdup(g_object_get_data(G_OBJECT(select), "file"));
	}
	g_signal_connect(wall_flow, "selected-children-changed", G_CALLBACK(on_wall_selected), NULL);
	return p;
}

static void wallpaper_shown(void)
{
	wall_credit_update();
}

/* ===================================================================== */
/* Help Improve G4 Linux (the second half): off unless ticked             */

static GtkWidget *share_check, *share_note;
static gboolean share;              /* send a report once the assistant has closed */

static GtkWidget *build_diagnostics(void)
{
	GtkWidget *p = page_new("help-browser", NULL, "Help Improve G4 Linux",
				"G4 Linux is tuned for each G4, model by model. A report about this Mac helps the team make it run "
				"better on yours.");
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	sui_class(box, "gs-info");
	gtk_widget_set_size_request(box, 470, -1);
	gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(box), sui_markup("<b>A report has:</b> this Mac's model, its processor, graphics, sound and Wi-Fi "
						    "chips, the drivers in use, and their error messages.", "gs-body", 0, 62),
			   FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), sui_markup("<b>It never has:</b> your name, your files, your passwords, the computer's "
						    "name, network names, or hardware addresses.", "gs-body", 0, 62),
			   FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p), box, FALSE, FALSE, 4);
	share_check = gtk_check_button_new_with_label("Share a report about this Mac with the G4 Linux team");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(share_check), FALSE);
	gtk_widget_set_halign(share_check, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(share_check, 10);
	gtk_box_pack_start(GTK_BOX(p), share_check, FALSE, FALSE, 0);
	share_note = sui_label("It's sent once, to G4 Linux's website, as setup finishes. Your password is asked for, "
			       "because the report reads the system's logs.", "gs-note", .5, 66);
	gtk_box_pack_start(GTK_BOX(p), share_note, FALSE, FALSE, 0);
	return p;
}

/* The choice, kept (~/.config/g4linux/diagnostics); if it's yes, one report, sent now
 * (g4-report --web, through pkexec: it reads the system's logs). */
static gboolean diagnostics_leave(void)
{
	gboolean yes = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(share_check));
	g_autofree char *f = config_file("diagnostics"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_autofree char *text = g_strdup_printf("# Help Improve G4 Linux, as the Setup Assistant asked: yes sends a report "
						"about this Mac (g4-report --web).\nshare=%s\n", yes ? "yes" : "no");
	g_file_set_contents(f, text, -1, NULL);
	share = yes;
	return TRUE;
}

/* ===================================================================== */
/* Done (the second half)                                                 */

static GtkWidget *build_done(void)
{
	const char *kind = sui_machine()->kind;
	g_autoptr(GdkPixbuf) logo = sui_logo(120);
	g_autofree char *sub = g_strdup_printf("Your %s is ready. Enjoy G4 Linux.", kind);
	GtkWidget *p = page_new(NULL, logo, "You're All Set", sub);
	gtk_widget_set_valign(p, GTK_ALIGN_CENTER);
	gtk_widget_set_vexpand(p, TRUE);
	GtkWidget *tips = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_set_halign(tips, GTK_ALIGN_CENTER);
	const char *lines[] = {
		"<b>System Settings</b>, in the Dock, has everything you chose here, and more.",
		"<b>Software Update</b> brings each new G4 Linux, big and small, from the menu bar.",
		"<b>The App Store</b> has more programs, made to run well on a G4.",
	};
	for (guint i = 0; i < G_N_ELEMENTS(lines); i++)
		gtk_box_pack_start(GTK_BOX(tips), sui_markup(lines[i], "gs-body", 0, 64), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p), tips, FALSE, FALSE, 10);
	return p;
}

/* The welcome's music, when the film (which has it) didn't come first. */
static void done_shown(void)
{
	if (after_film || music)
		return;
	g_autofree char *wav = sui_data("sounds/welcome.wav"), *aplay = g_find_program_in_path("aplay");
	if (aplay && g_file_test(wav, G_FILE_TEST_EXISTS)) {
		const char *argv[] = {aplay, "-q", wav, NULL};
		g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
			      NULL, NULL, &music, NULL);
	}
}

static gboolean done_leave(void)
{
	g_autofree char *marker = config_file("setup-user");
	g_unlink(marker);
	return TRUE;
}

/* ===================================================================== */
/* The window: the backdrop, the card, the buttons                        */

static void backdrop_from(const char *file)
{
	if (backdrop)
		cairo_surface_destroy(backdrop);
	backdrop = sui_frosted(file, SW, SH, .34);
	gtk_widget_queue_draw(bg);
}

static gboolean on_bg_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	if (fade < 1) {
		if (desk_shot) {
			cairo_set_source_surface(cr, desk_shot, 0, 0);
			cairo_paint(cr);
		} else {
			cairo_set_source_rgb(cr, 0, 0, 0);
			cairo_paint(cr);
		}
	}
	if (backdrop) {
		cairo_set_source_surface(cr, backdrop, 0, 0);
		cairo_paint_with_alpha(cr, fade);
	}
	return FALSE;
}

static gboolean on_fade_tick(GtkWidget *w, GdkFrameClock *c, gpointer u)
{
	(void)c; (void)u;
	double t = (g_get_monotonic_time() - fade_start) / 1000.0 / 450.0;
	fade = CLAMP(t * t * (3 - 2 * t), 0, 1);
	gtk_widget_set_opacity(card, fade);
	gtk_widget_queue_draw(w);
	if (t >= 1) {
		fade = 1;
		gtk_widget_set_opacity(card, 1);
		if (desk_shot)
			cairo_surface_destroy(desk_shot), desk_shot = NULL;
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

/* Straight to the desktop, as a Mac goes after setting up: the new account's name and
 * password for g4-dm's first login, once, through a pipe only root can open (dm.h's HANDOFF),
 * in the login window's own words (a length byte and the name, a length byte and the
 * password, then 0). A child of ours waits to write it until g4-dm opens the pipe as it
 * starts; g4-dm checks the password with PAM as for any login, unlocks the keychain with it,
 * and removes the pipe. Never on disk, in arguments or the environment; if g4-dm doesn't
 * come for it within five minutes, the child goes and the login window shows as usual. */
static void handoff_start(void)
{
	if (!system_mode || !made || !acct_login || !acct_pw)
		return;
	size_t nl = strlen(acct_login), pl = strlen(acct_pw), len = 0;
	if (!nl || nl > 255 || pl > 255)
		return;
	unsigned char msg[2 + 255 + 255 + 1];
	msg[len++] = (unsigned char)nl;
	memcpy(msg + len, acct_login, nl), len += nl;
	msg[len++] = (unsigned char)pl;
	memcpy(msg + len, acct_pw, pl), len += pl;
	msg[len++] = 0;
	if (dry) {
		g_printerr("would hand %s's first session to the login screen (%zu bytes on %s)\n", acct_login, len, HANDOFF);
		explicit_bzero(msg, sizeof msg);
		return;
	}
	unlink(HANDOFF);
	if (mkfifo(HANDOFF, 0600) != 0 || chmod(HANDOFF, 0600) != 0) {
		g_printerr("g4-setup-assistant: no hand-over (%s): the login window instead\n", g_strerror(errno));
		explicit_bzero(msg, sizeof msg);
		return;
	}
	pid_t pid = fork();
	if (pid == 0) {
		/* (between fork and exit: system calls only) */
		setsid();
		for (int fd = 0; fd < 1024; fd++)
			close(fd);
		alarm(300);
		int fd = open(HANDOFF, O_WRONLY);       /* until g4-dm opens it */
		if (fd >= 0) {
			size_t off = 0;
			while (off < len) {
				ssize_t w = write(fd, msg + off, len - off);
				if (w <= 0)
					break;
				off += (size_t)w;
			}
			close(fd);
		}
		explicit_bzero(msg, sizeof msg);
		_exit(0);
	}
	if (pid < 0)
		unlink(HANDOFF);
	explicit_bzero(msg, sizeof msg);
}

static void finish(void)
{
	handoff_start();
	if (acct_pw)
		explicit_bzero(acct_pw, strlen(acct_pw));
	if (music > 0) {
		kill(music, SIGTERM);
		waitpid(music, NULL, 0);
		music = 0;
	}
	/* The report, once this window has gone: pkexec's password sheet then comes up on the
	 * desktop, not under the assistant. */
	if (share) {
		const char *argv[] = {"pkexec", "/usr/bin/g4-report", "--web", NULL};
		if (dry)
			say_run(argv);
		else
			g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, NULL);
	}
	gtk_main_quit();
}

static void page_buttons(void)
{
	const Page *p = &pages[cur];
	gboolean first = TRUE;
	for (int i = cur - 1; i >= 0; i--)
		if (!pages[i].wanted || pages[i].wanted())
			first = FALSE;
	gboolean busy = !strcmp(p->id, "making");
	gtk_widget_set_visible(back_btn, !first && !busy && strcmp(p->id, "ready") && strcmp(p->id, "done"));
	gtk_widget_set_visible(go_btn, !busy);
	gtk_button_set_label(GTK_BUTTON(go_btn), p->go ? p->go : "Continue");
	gtk_widget_set_visible(link_btn, !strcmp(p->id, "wifi"));
	gtk_button_set_label(GTK_BUTTON(link_btn), "Continue Without Wi-Fi");
	if (!strcmp(p->id, "wifi"))
		gtk_widget_set_visible(link_btn, station && !online());
	gtk_widget_grab_default(go_btn);
}

static void go_to(int i, int dir)
{
	if (i < 0 || i >= n_pages)
		return;
	cur = i;
	gtk_stack_set_transition_type(GTK_STACK(stack), dir >= 0 ? GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT : GTK_STACK_TRANSITION_TYPE_SLIDE_RIGHT);
	gtk_stack_set_visible_child(GTK_STACK(stack), pages[i].page);
	page_buttons();
	/* Return means Continue, unless the page starts in a list or a field (its shown()) */
	gtk_widget_grab_focus(go_btn);
	if (pages[i].shown)
		pages[i].shown();
	if (g_getenv("G4_SETUP_SAY_PAGE"))
		g_printerr("page: %s\n", pages[i].id);
}

static void next_page(void)
{
	if (cur < 0)
		return;
	const Page *p = &pages[cur];
	if (p->leave && !p->leave())
		return;
	for (int i = cur + 1; i < n_pages; i++)
		if (!pages[i].wanted || pages[i].wanted()) {
			go_to(i, 1);
			return;
		}
	finish();
}

static void prev_page(void)
{
	for (int i = cur - 1; i >= 0; i--)
		if ((!pages[i].wanted || pages[i].wanted()) && strcmp(pages[i].id, "making")) {
			go_to(i, -1);
			return;
		}
}

static const char *ASSISTANT_CSS =
	".sa-card { background-color: alpha(@g4_window, .97); border-radius: 12px;"
	"  box-shadow: 0 18px 46px rgba(0,0,0,.45), 0 0 0 1px rgba(0,0,0,.10); }"
	".sa-footer { padding: 14px 22px 18px 22px; }"
	".sa-card flowbox, .sa-card flowbox:backdrop, popover flowbox { background-color: transparent; }"
	"flowboxchild { border-radius: 6px; padding: 3px; }"
	"flowboxchild:selected { background-color: @g4_accent; }";

static Page SYSTEM_PAGES[] = {
	{"welcome", build_welcome, NULL, NULL, NULL, NULL, NULL},
	{"region", build_region, region_shown, NULL, NULL, NULL, NULL},
	{"keyboard", build_keyboard, keyboard_shown, NULL, NULL, NULL, NULL},
	{"wifi", build_wifi, wifi_shown, NULL, NULL, NULL, NULL},
	{"account", build_account, account_shown, account_leave, NULL, NULL, NULL},
	{"making", build_making, making_shown, NULL, NULL, NULL, NULL},
	{"ready", build_ready, NULL, NULL, NULL, "Continue", NULL},
};

static Page USER_PAGES[] = {
	{"wifi", build_wifi, wifi_shown, NULL, wifi_wanted, NULL, NULL},
	{"appearance", build_appearance, NULL, NULL, NULL, NULL, NULL},
	{"wallpaper", build_wallpaper, wallpaper_shown, NULL, NULL, NULL, NULL},
	{"diagnostics", build_diagnostics, NULL, diagnostics_leave, NULL, NULL, NULL},
	{"done", build_done, done_shown, done_leave, NULL, "Get Started", NULL},
};

int main(int argc, char **argv)
{
	const char *start_at = NULL;
	gboolean user = FALSE;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--system"))
			system_mode = TRUE;
		else if (!strcmp(argv[i], "--after-film"))
			after_film = user = TRUE;
		else if (!strcmp(argv[i], "--user"))
			user = TRUE;
		else if (!strcmp(argv[i], "--page") && i + 1 < argc)
			start_at = argv[++i];
	}
	dry = g_getenv("G4_SETUP_DRY") != NULL;
	if (!system_mode && !user) {
		g_printerr("usage: g4-setup-assistant --system | --after-film | --user [--page ID]\n");
		return 2;
	}
	/* The film execs this at every first login: nothing to do unless the marker says so, and
	 * then no window at all. */
	if (after_film) {
		g_autofree char *marker = config_file("setup-user");
		if (!g_file_test(marker, G_FILE_TEST_EXISTS))
			return 0;
	}
	if (system_mode && !dry && getuid() != 0) {
		g_printerr("g4-setup-assistant: --system runs as root, before the login window\n");
		return 1;
	}

	gdk_set_allowed_backends("x11");
	gtk_init(&argc, &argv);
	g_set_prgname("g4-setup-assistant");
	g_set_application_name("Setup Assistant");
	sui_init(system_mode);
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, ASSISTANT_CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	GdkWindow *root = gdk_get_default_root_window();
	SW = gdk_window_get_width(root);
	SH = gdk_window_get_height(root);

	/* What's on the screen now (the film's last frame: the desktop), to fade in from. */
	if (!system_mode) {
		GdkPixbuf *shot = gdk_pixbuf_get_from_window(root, 0, 0, SW, SH);
		if (shot) {
			desk_shot = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, SH);
			cairo_t *cr = cairo_create(desk_shot);
			gdk_cairo_set_source_pixbuf(cr, shot, 0, 0);
			cairo_paint(cr);
			cairo_destroy(cr);
			g_object_unref(shot);
		}
	}
	g_autofree char *chosen = NULL, *wf = config_file("wallpaper");
	if (!system_mode && g_file_get_contents(wf, &chosen, NULL, NULL))
		g_strstrip(chosen);
	backdrop = sui_frosted(chosen && g_file_test(chosen, G_FILE_TEST_EXISTS) ? chosen : NULL, SW, SH, .34);

	win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(win), "Setup Assistant");
	gtk_window_set_decorated(GTK_WINDOW(win), FALSE);
	gtk_window_set_default_size(GTK_WINDOW(win), SW, SH);
	gtk_window_move(GTK_WINDOW(win), 0, 0);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(win), TRUE);
	gtk_window_set_keep_above(GTK_WINDOW(win), TRUE);
	gtk_window_fullscreen(GTK_WINDOW(win));
	g_signal_connect(win, "delete-event", G_CALLBACK(gtk_true), NULL);

	GtkWidget *overlay = gtk_overlay_new();
	gtk_container_add(GTK_CONTAINER(win), overlay);
	bg = gtk_drawing_area_new();
	gtk_widget_set_size_request(bg, SW, SH);
	g_signal_connect(bg, "draw", G_CALLBACK(on_bg_draw), NULL);
	gtk_container_add(GTK_CONTAINER(overlay), bg);

	/* The card: as big as the 12-inch's screen allows, a little bigger on the 15- and 17-inch. */
	int cw = CLAMP((int)(SW * .70), 690, 820), ch = CLAMP((int)(SH * .76), 560, 640);
	cw = MIN(cw, SW - 24);
	ch = MIN(ch, SH - 24);
	card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	sui_class(card, "sa-card");
	gtk_widget_set_size_request(card, cw, ch);
	gtk_widget_set_halign(card, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(card, GTK_ALIGN_CENTER);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), card);

	stack = gtk_stack_new();
	gtk_stack_set_transition_duration(GTK_STACK(stack), 260);
	gtk_stack_set_homogeneous(GTK_STACK(stack), TRUE);
	gtk_widget_set_margin_top(stack, 30);
	gtk_widget_set_margin_start(stack, 40);
	gtk_widget_set_margin_end(stack, 40);
	gtk_box_pack_start(GTK_BOX(card), stack, TRUE, TRUE, 0);

	GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	sui_class(foot, "sa-footer");
	sui_class(foot, "gs-buttons");
	link_btn = sui_button("", "gs-link", G_CALLBACK(next_page), NULL);
	back_btn = sui_button("Back", NULL, G_CALLBACK(prev_page), NULL);
	go_btn = sui_button("Continue", "suggested-action", G_CALLBACK(next_page), NULL);
	gtk_widget_set_can_default(go_btn, TRUE);
	gtk_box_pack_start(GTK_BOX(foot), link_btn, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(foot), go_btn, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(foot), back_btn, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(link_btn, TRUE);
	gtk_widget_set_no_show_all(back_btn, TRUE);
	gtk_widget_set_no_show_all(go_btn, TRUE);
	gtk_box_pack_end(GTK_BOX(card), foot, FALSE, FALSE, 0);

	pages = system_mode ? SYSTEM_PAGES : USER_PAGES;
	n_pages = system_mode ? (int)G_N_ELEMENTS(SYSTEM_PAGES) : (int)G_N_ELEMENTS(USER_PAGES);
	for (int i = 0; i < n_pages; i++) {
		pages[i].page = pages[i].build();
		gtk_stack_add_named(GTK_STACK(stack), pages[i].page, pages[i].id);
	}

	gtk_widget_set_opacity(card, 0);
	gtk_widget_show_all(win);
	gtk_window_set_default(GTK_WINDOW(win), go_btn);
	/* Before the login window there's no window manager: the keyboard is given to us. */
	if (system_mode) {
		GdkWindow *gw = gtk_widget_get_window(win);
		gdk_window_set_cursor(gw, gdk_cursor_new_from_name(gdk_display_get_default(), "default"));
		gdk_window_focus(gw, GDK_CURRENT_TIME);
	}

	int first = 0;
	for (int i = 0; i < n_pages; i++)
		if (start_at && !strcmp(pages[i].id, start_at))
			first = i;
	if (!start_at)
		while (first < n_pages - 1 && pages[first].wanted && !pages[first].wanted())
			first++;
	cur = first;
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
	go_to(first, 0);
	if (g_getenv("G4_SETUP_NO_FADE"))
		fade = 1, gtk_widget_set_opacity(card, 1);
	else {
		fade_start = g_get_monotonic_time();
		gtk_widget_add_tick_callback(bg, on_fade_tick, NULL, NULL);
	}
	gtk_main();
	return 0;
}
