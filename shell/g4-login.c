/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-login: G4 Linux's login window, as Catalina's: the wallpaper blurred and dimmed
 * behind; the person's round picture in the middle, their name under it, and a
 * rounded password field ("Enter Password"; an arrow inside it once typing starts,
 * ⇪ when Caps Lock is on; a wrong password shakes it). With more than one account,
 * their pictures in a row first, to choose from (and Other… to type a name). Sleep,
 * Restart and Shut Down along the bottom; the time at the top in the middle, the
 * battery and Wi-Fi at the top right. Always Light: it runs before anyone has logged
 * in, so before anyone's choice.
 *
 *   g4-login -fFD ...     what the login manager runs: the answer goes to file descriptor FD
 *   g4-login --test       try it: shows what it would send, checks nothing
 *   g4-login --login-wallpaper FILE   FILE as this window shows it (blurred, dimmed, a
 *                         quarter of the screen's size), a PNG on standard output: run
 *                         as the person by g4-settingsd, which has the helper keep it
 *
 * What it sends, from WDM's Greet.c: the name and the password, each a length
 * byte and that many bytes; then 0 to log in, or 2 (restart) or 3 (shut down)
 * with another string, then 0. WDM replies with SIGUSR1 if the password is
 * wrong, and SIGTERM when it is time to go.
 *
 * g4-dm (G4 Linux 27's login manager, apps/dm) runs it as "g4-login -f3 --g4-dm",
 * as its own unprivileged account. The protocol is the same, but Shift held is sent
 * as the session's name ("basic"), g4-dm writes the note for g4-session (this
 * account can't), and there is Sleep (code 5: g4-dm keeps this window up). FD 3 is a
 * socket: when a login is refused for a reason other than the password (locked
 * after too many tries, logins off, an expired password or account), g4-dm sends a
 * byte saying which, then SIGUSR2.
 *
 * The wallpaper is read at a quarter of the screen's size (a JPEG decodes at that size,
 * much faster) and blurred there, then drawn full size; and it's put on the screen (as
 * the root window's background) before GTK starts, which takes a G4 most of the time
 * this window needs: the screen shows the login picture at once, the window over it. (G4_LOGIN_SAMPLE=1 with --test: a battery and Wi-Fi to
 * show, for screenshots on a machine with neither.)
 */
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <glib-unix.h>
#include <cairo-xlib.h>
#include <fcntl.h>
#include <math.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define DATA "/usr/share/g4linux"
static int SW, SH;
/* (glass.h is g4-shell's too: of it, this uses the wallpaper's name and the blur.) */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "glass.h"
#pragma GCC diagnostic pop

typedef struct { char *login, *name, *wallpaper; cairo_surface_t *picture, *soft; } User;

static GPtrArray *users;
static gboolean listing;           /* the accounts in a row, to choose from */
static int sel;                    /* ...the one marked (users->len: Other…) */
static int chosen;                 /* the password asked for: which user; -1: typing a name */
static int fd = -1;
static gboolean testing, waiting, sample;
static gboolean g4dm;              /* g4-dm: started with --g4-dm, not by WDM */
static GtkWidget *win, *fixed, *name_box, *pass_box;
static cairo_surface_t *back;
static const char *message = "";
static int px, py;                 /* where the password box is */
static double started;             /* (when it started, for how long it took to show) */

#define FACE 84                    /* the picture's size */
#define LIST_FACE 76               /* ...in the row of accounts */
#define LIST_STEP 132
#define BOX_W 200
#define BOX_H 28
#define MAX_USERS 8

static const double COLOURS[6][6] = {     /* a circle's top and bottom colours */
	{.45, .82, .98, .05, .46, .93}, {.99, .72, .40, .93, .37, .16}, {.60, .88, .45, .18, .62, .30},
	{.86, .56, .90, .52, .22, .62}, {.99, .55, .58, .86, .16, .30}, {.99, .85, .42, .96, .62, .10}};

/* ---- Talking to the login manager ---- */

static void put_string(const char *s)
{
	unsigned char n = MIN(strlen(s), 255);
	if (write(fd, &n, 1) != 1 || write(fd, s, n) != n)
		exit(1);
}
static void put_byte(unsigned char c)
{
	if (write(fd, &c, 1) != 1)
		exit(1);
}

static gboolean wrong(gpointer u);
static gboolean leave(gpointer u) { (void)u; gtk_main_quit(); return FALSE; }

static void say(const char *what)
{
	message = what;
	gtk_widget_queue_draw(win);
}

static const char *who(void)
{
	return chosen >= 0 ? ((User *)users->pdata[chosen])->login : gtk_entry_get_text(GTK_ENTRY(name_box));
}

static void log_in(void)
{
	if (waiting || listing || !*who())
		return;
	waiting = TRUE;
	say("");
	gtk_widget_set_sensitive(pass_box, FALSE);
	const char *password = gtk_entry_get_text(GTK_ENTRY(pass_box));
	if (testing) {
		g_print("log in: %s, a password of %u bytes\n", who(), (unsigned)strlen(password));
		g_timeout_add(700, *password ? leave : wrong, NULL);
		return;
	}
	/* Shift held as you log in, as on the Mac: a basic session, without the
	 * desktop's effects (g4-session looks for this note). */
	GdkModifierType mods = gdk_keymap_get_modifier_state(gdk_keymap_get_for_display(gdk_display_get_default()));
	if (!g4dm) {               /* (g4-dm: it writes the note itself, once the password is right) */
		g_autofree char *note = g_strdup_printf("/run/g4linux/basic-session-%s", who());
		g_mkdir_with_parents("/run/g4linux", 0755);
		if (mods & GDK_SHIFT_MASK)
			g_file_set_contents(note, "", 0, NULL);
		else
			g_unlink(note);
	}
	put_string(who());
	put_string(password);
	/* The session: WDM hands "WindowMaker" to Xsession, which keeps it in
	 * ~/.wm_style, and Xclients starts G4 Linux's session (g4-session) for it.
	 * g4-dm takes "basic" as Shift held (anything else: the usual session). */
	put_byte(1);
	put_string(g4dm && (mods & GDK_SHIFT_MASK) ? "basic" : "WindowMaker");
	put_byte(0);
}

/* Restart (2), Shut Down (3), Sleep (5: g4-dm only; this window stays). */
static void power(int code)
{
	if (testing) {
		g_print("power: %d\n", code);
		if (code != 5)
			gtk_main_quit();
		return;
	}
	put_string("");
	put_string("");
	put_byte(code);
	put_string(code == 2 ? "restart" : code == 3 ? "shut down" : "sleep");
	put_byte(0);
}

/* ---- Wrong password: the field shakes its head ---- */

static gboolean shake(gpointer u)
{
	static const int at[] = {-12, 12, -10, 10, -6, 6, -3, 0};
	static guint n;
	(void)u;
	gtk_fixed_move(GTK_FIXED(fixed), pass_box, px + at[n], py);
	gtk_widget_queue_draw(win);
	if (++n < G_N_ELEMENTS(at))
		return TRUE;
	n = 0;
	return FALSE;
}
static gboolean wrong(gpointer u)
{
	(void)u;
	waiting = FALSE;
	gtk_entry_set_text(GTK_ENTRY(pass_box), "");
	gtk_widget_set_sensitive(pass_box, TRUE);
	gtk_widget_grab_focus(pass_box);
	say("That didn’t match. Try again.");
	g_timeout_add(45, shake, NULL);
	return !testing;       /* the signal may come again */
}
/* g4-dm: refused for another reason; the byte it sent first says which. */
static gboolean refused(gpointer u)
{
	char why = 'L';
	if (recv(fd, &why, 1, MSG_DONTWAIT) != 1)
		why = 'L';
	wrong(u);
	say(why == 'N' ? "Logging in is turned off for now." :
	    why == 'E' ? "Your password has expired. Change it at the text console first." :
	    why == 'X' ? "This account has expired." :
	    why == 'D' ? "This account can’t log in here." :
	                 "Too many tries. Wait a few minutes, then try again.");
	return TRUE;
}

/* ---- The battery and Wi-Fi (as the menu bar finds them; no privileges needed) ---- */

static double battery = -1;
static gboolean charging;
static int wifi = -1;                  /* -1: no Wi-Fi; 0: not joined; 3: joined */

static double number_in(const char *dir, const char *name)
{
	g_autofree char *path = g_build_filename(dir, name, NULL), *s = NULL;
	return g_file_get_contents(path, &s, NULL, NULL) ? g_ascii_strtod(s, NULL) : -1;
}

static void read_hardware(void)
{
	if (sample) {
		battery = 84;
		charging = FALSE;
		wifi = 3;
		return;
	}
	battery = -1;
	charging = FALSE;
	g_autoptr(GDir) d = g_dir_open("/sys/class/power_supply", 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));) {
		g_autofree char *dir = g_build_filename("/sys/class/power_supply", n, NULL);
		double full = number_in(dir, "energy_full"), now = number_in(dir, "energy_now"), pc = number_in(dir, "capacity");
		if (full > 0 && now >= 0)
			battery = CLAMP(100 * now / full, 0, 100);
		else if (pc >= 0)
			battery = pc;
		else
			continue;
		g_autofree char *path = g_build_filename(dir, "status", NULL), *s = NULL;
		charging = g_file_get_contents(path, &s, NULL, NULL) && g_str_has_prefix(s, "Charging");
		break;
	}
	/* A Wi-Fi card (one the kernel's Wi-Fi layer drives); joined if its link is up. */
	wifi = -1;
	g_autoptr(GDir) nd = g_dir_open("/sys/class/net", 0, NULL);
	for (const char *n; nd && (n = g_dir_read_name(nd));) {
		g_autofree char *phy = g_build_filename("/sys/class/net", n, "phy80211", NULL);
		if (!g_file_test(phy, G_FILE_TEST_EXISTS))
			continue;
		g_autofree char *op = g_build_filename("/sys/class/net", n, "operstate", NULL), *s = NULL;
		wifi = g_file_get_contents(op, &s, NULL, NULL) && g_str_has_prefix(s, "up") ? 3 : 0;
		break;
	}
}

/* ---- Drawing ---- */

static void text_at(cairo_t *cr, const char *s, const char *font, double x, double y, double alpha, int align)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_from_string(font);
	int w, h;
	pango_layout_set_font_description(l, d);
	pango_layout_set_text(l, s, -1);
	pango_layout_get_pixel_size(l, &w, &h);
	double left = align == 0 ? floor(x - w / 2.) : align > 0 ? floor(x - w) : floor(x);
	cairo_set_source_rgba(cr, 0, 0, 0, .30 * alpha);
	cairo_move_to(cr, left, y + 1);
	pango_cairo_show_layout(cr, l);
	cairo_set_source_rgba(cr, 1, 1, 1, alpha);
	cairo_move_to(cr, left, y);
	pango_cairo_show_layout(cr, l);
	pango_font_description_free(d);
	g_object_unref(l);
}
static void text(cairo_t *cr, const char *s, const char *font, double x, double y, double alpha)
{
	text_at(cr, s, font, x, y, alpha, 0);
}

/* A person's picture, as System Settings keeps a copy for the login window (which
 * can't read home folders): /var/lib/g4linux/pictures/LOGIN.png, root's, put there
 * by g4-settings-helper (a checked PNG of 1024 x 1024 at most). NULL: none. */
static cairo_surface_t *picture_of(const char *login)
{
	g_autofree char *f = g_strdup_printf("/var/lib/g4linux/pictures/%s.png", login);
	struct stat st;
	if (lstat(f, &st) || !S_ISREG(st.st_mode) || st.st_uid != 0 || st.st_size > (1 << 20))
		return NULL;
	cairo_surface_t *s = cairo_image_surface_create_from_png(f);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(s);
		return NULL;
	}
	return s;
}

/* A person's wallpaper as the login window shows it (blurred and dimmed, a quarter of the
 * screen's size), as System Settings keeps a copy (which this can't make: it can't read
 * home folders, where their own pictures are): /var/lib/g4linux/login-wallpapers/LOGIN.png,
 * root's, put there by g4-settings-helper (a checked PNG of 1024 x 1024 at most). NULL: none. */
static cairo_surface_t *soft_wallpaper_of(const char *login)
{
	g_autofree char *f = g_strdup_printf("/var/lib/g4linux/login-wallpapers/%s.png", login);
	struct stat st;
	if (lstat(f, &st) || !S_ISREG(st.st_mode) || st.st_uid != 0 || st.st_size > (1 << 20))
		return NULL;
	cairo_surface_t *s = cairo_image_surface_create_from_png(f);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(s);
		return NULL;
	}
	return s;
}

static void ring(cairo_t *cr, double x, double y, double r)
{
	cairo_arc(cr, x, y, r - .75, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 1, 1, 1, .55);
	cairo_set_line_width(cr, 1.5);
	cairo_stroke(cr);
}

/* A picture: theirs, or a circle in a colour with their initial; i < 0: Other…, a
 * person's outline. */
static void face(cairo_t *cr, double x, double y, double r, int i, const char *name, cairo_surface_t *picture)
{
	cairo_arc(cr, x, y + 1.5, r + 1, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 0, 0, 0, .22);
	cairo_fill(cr);
	if (picture) {
		int pw = cairo_image_surface_get_width(picture), ph = cairo_image_surface_get_height(picture);
		cairo_save(cr);
		cairo_arc(cr, x, y, r, 0, 2 * G_PI);
		cairo_clip(cr);
		double k = 2 * r / MIN(pw, ph);
		cairo_translate(cr, x - pw * k / 2, y - ph * k / 2);
		cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, picture, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
		cairo_paint(cr);
		cairo_restore(cr);
		ring(cr, x, y, r);
		return;
	}
	if (i < 0) {
		/* Other…: grey, a person's outline in white. */
		cairo_arc(cr, x, y, r, 0, 2 * G_PI);
		cairo_set_source_rgba(cr, .62, .64, .68, 1);
		cairo_fill(cr);
		cairo_save(cr);
		cairo_arc(cr, x, y, r, 0, 2 * G_PI);
		cairo_clip(cr);
		cairo_set_source_rgba(cr, 1, 1, 1, .92);
		cairo_arc(cr, x, y - r * .18, r * .32, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_arc(cr, x, y + r * .95, r * .62, G_PI, 2 * G_PI);
		cairo_fill(cr);
		cairo_restore(cr);
		ring(cr, x, y, r);
		return;
	}
	const double *c = COLOURS[i % 6];
	cairo_pattern_t *g = cairo_pattern_create_linear(0, y - r, 0, y + r);
	cairo_pattern_add_color_stop_rgb(g, 0, c[0], c[1], c[2]);
	cairo_pattern_add_color_stop_rgb(g, 1, c[3], c[4], c[5]);
	cairo_arc(cr, x, y, r, 0, 2 * G_PI);
	cairo_set_source(cr, g);
	cairo_fill(cr);
	cairo_pattern_destroy(g);
	ring(cr, x, y, r);
	gunichar first = g_unichar_toupper(g_utf8_get_char(name));
	char letter[8] = {0};
	g_unichar_to_utf8(first ? first : '?', letter);
	g_autofree char *font = g_strdup_printf("Inter Semi-Bold %dpx", (int)(r * .95));
	text(cr, letter, font, x, y - r * .60, 1);
}

static double face_y(void) { return SH * .40; }
static int count(void) { return (int)users->len + 1; }      /* the row: each account, then Other… */
static double list_x(int i) { return SW / 2. + (i - (count() - 1) / 2.) * LIST_STEP; }

/* The round buttons along the bottom: Sleep, Restart and Shut Down; or, having chosen
 * someone from the row, Cancel (back to it). With just one account there's no row: Other…
 * beside them, to type a name (and Back from that). */
enum { B_SLEEP, B_RESTART, B_SHUT_DOWN, B_CANCEL, B_OTHER, B_BACK };
static int buttons[4], nbuttons;
static int over = -1;

static void set_buttons(void)
{
	nbuttons = 0;
	if (!listing && users->len > 1) {
		buttons[nbuttons++] = B_CANCEL;
		return;
	}
	if (g4dm || testing)
		buttons[nbuttons++] = B_SLEEP;
	buttons[nbuttons++] = B_RESTART;
	buttons[nbuttons++] = B_SHUT_DOWN;
	if (users->len == 1)
		buttons[nbuttons++] = chosen < 0 ? B_BACK : B_OTHER;
}
static double button_x(int i) { return SW / 2. + (i - (nbuttons - 1) / 2.) * 96; }
static double button_y(void) { return SH - 86; }

static const char *button_label(int b)
{
	return b == B_SLEEP ? "Sleep" : b == B_RESTART ? "Restart" : b == B_SHUT_DOWN ? "Shut Down" :
	       b == B_OTHER ? "Other…" : b == B_BACK ? "Back" : "Cancel";
}

static void glyph(cairo_t *cr, int b, double x, double y)
{
	cairo_set_source_rgba(cr, 1, 1, 1, .95);
	cairo_set_line_width(cr, 2);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	if (b == B_SLEEP) {
		/* A crescent moon. */
		cairo_arc(cr, x, y, 8, 0, 2 * G_PI);
		cairo_arc_negative(cr, x + 4.5, y - 3.5, 6.5, 2 * G_PI, 0);
		cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
		cairo_fill(cr);
		cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
	} else if (b == B_RESTART) {
		cairo_arc(cr, x, y, 7, -G_PI * .15, G_PI * 1.45);
		cairo_stroke(cr);
		cairo_move_to(cr, x + 10.5, y - 6.5);
		cairo_line_to(cr, x + 8, y + .5);
		cairo_line_to(cr, x + 2.5, y - 4.5);
		cairo_close_path(cr);
		cairo_fill(cr);
	} else if (b == B_SHUT_DOWN) {
		cairo_arc(cr, x, y + .5, 7, -G_PI * .32, G_PI * 1.32);
		cairo_stroke(cr);
		cairo_move_to(cr, x, y - 8.5);
		cairo_line_to(cr, x, y - .5);
		cairo_stroke(cr);
	} else if (b == B_OTHER) {
		/* A person. */
		cairo_arc(cr, x, y - 3.5, 3.6, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_arc(cr, x, y + 8.5, 7, G_PI, 2 * G_PI);
		cairo_fill(cr);
	} else if (b == B_BACK) {
		cairo_move_to(cr, x + 2, y - 6);
		cairo_line_to(cr, x - 4, y);
		cairo_line_to(cr, x + 2, y + 6);
		cairo_stroke(cr);
	} else {
		cairo_move_to(cr, x - 5, y - 5);
		cairo_line_to(cr, x + 5, y + 5);
		cairo_move_to(cr, x + 5, y - 5);
		cairo_line_to(cr, x - 5, y + 5);
		cairo_stroke(cr);
	}
}

/* The battery and the Wi-Fi fan, white, as the menu bar draws them. */
static void draw_status(cairo_t *cr)
{
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree char *when = g_date_time_format(now, "%a %-d %b  %-l:%M %p");
	text(cr, g_strstrip(when), "Inter Semi-Bold 14px", SW / 2., 7, .95);
	double x = SW - 14;
	if (wifi >= 0) {
		double cx = x - 9, cy = 21;
		for (int i = 3; i >= 1; i--) {
			cairo_new_path(cr);
			cairo_set_source_rgba(cr, 1, 1, 1, wifi >= i ? .95 : .35);
			if (i == 1) {
				cairo_move_to(cr, cx, cy);
				cairo_arc(cr, cx, cy, 3.6, -G_PI * .75, -G_PI * .25);
				cairo_close_path(cr);
				cairo_fill(cr);
			} else {
				double r = 4.1 + 4.2 * (i - 1);
				cairo_set_line_width(cr, 2);
				cairo_arc(cr, cx, cy, r, -G_PI * .75, -G_PI * .25);
				cairo_stroke(cr);
			}
		}
		x -= 30;
	}
	if (battery >= 0) {
		double by = 10;
		cairo_new_path(cr);
		cairo_set_source_rgba(cr, 1, 1, 1, .55);
		cairo_set_line_width(cr, 1);
		rounded(cr, x - 24 + .5, by + .5, 21, 10, 3);
		cairo_stroke(cr);
		cairo_arc(cr, x - 24 + 23, by + 5.5, 1.8, -G_PI / 2, G_PI / 2);
		cairo_fill(cr);
		if (charging)
			cairo_set_source_rgb(cr, .18, .72, .32);
		else
			cairo_set_source_rgba(cr, 1, 1, 1, .95);
		rounded(cr, x - 24 + 2, by + 2, MAX(3, 18 * battery / 100), 7, 1.6);
		cairo_fill(cr);
		g_autofree char *pc = g_strdup_printf("%.0f%%", battery);
		text_at(cr, pc, "Inter Semi-Bold 14px", x - 30, 7, .95, 1);
	}
}

/* "Enter Password" (and "Name"): drawn under the field, as GTK hides an entry's own
 * placeholder once it has the keyboard, and the Mac's shows until typing starts. The
 * field is see-through: it shows, a little softened. */
static void placeholder(cairo_t *cr, GtkWidget *entry, const char *words)
{
	if (!gtk_widget_get_visible(entry) || gtk_entry_get_text_length(GTK_ENTRY(entry)))
		return;
	GtkAllocation a;
	gtk_widget_get_allocation(entry, &a);
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_from_string("Inter Medium 13px");
	int w, h;
	pango_layout_set_font_description(l, d);
	pango_layout_set_text(l, words, -1);
	pango_layout_get_pixel_size(l, &w, &h);
	cairo_set_source_rgba(cr, 1, 1, 1, .78);
	cairo_move_to(cr, a.x + 11, a.y + (a.height - h) / 2.);
	pango_cairo_show_layout(cr, l);
	pango_font_description_free(d);
	g_object_unref(l);
}

static void field_marks(cairo_t *cr);

static gboolean on_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	cairo_set_source_surface(cr, back, 0, 0);
	cairo_paint(cr);
	draw_status(cr);

	double y = face_y();
	if (listing) {
		/* The row: each account, then Other…; the one marked a little larger. */
		for (int i = 0; i < count(); i++) {
			gboolean on = i == sel;
			double r = LIST_FACE / 2. + (on ? 4 : 0);
			User *p = i < (int)users->len ? users->pdata[i] : NULL;
			if (on) {
				cairo_arc(cr, list_x(i), y, r + 6, 0, 2 * G_PI);
				cairo_set_source_rgba(cr, 1, 1, 1, .28);
				cairo_fill(cr);
			}
			face(cr, list_x(i), y, r, p ? i : -1, p ? p->name : "?", p ? p->picture : NULL);
			text(cr, p ? p->name : "Other…", on ? "Inter Semi-Bold 15px" : "Inter Medium 15px", list_x(i),
			     y + LIST_FACE / 2. + 14, on ? 1 : .85);
		}
	} else if (chosen >= 0) {
		User *p = users->pdata[chosen];
		face(cr, SW / 2., y, FACE / 2., chosen, p->name, p->picture);
		text(cr, p->name, "Inter Semi-Bold 17px", SW / 2., y + FACE / 2 + 11, 1);
	} else {
		face(cr, SW / 2., y, FACE / 2., -1, "?", NULL);
		text(cr, "Other…", "Inter Semi-Bold 17px", SW / 2., y + FACE / 2 + 11, 1);
	}
	if (!listing) {
		placeholder(cr, pass_box, waiting ? "" : "Enter Password");
		placeholder(cr, name_box, "Name");
		field_marks(cr);
	}
	if (*message && !listing)
		text(cr, message, "Inter Medium 14px", SW / 2., py + BOX_H + 12, 1);

	for (int i = 0; i < nbuttons; i++) {
		double x = button_x(i), b = button_y();
		cairo_arc(cr, x, b, 20, 0, 2 * G_PI);
		cairo_set_source_rgba(cr, 1, 1, 1, over == i ? .36 : .20);
		cairo_fill(cr);
		glyph(cr, buttons[i], x, b);
		text(cr, button_label(buttons[i]), "Inter Medium 13px", x, b + 26, .92);
	}
	if (started > 0) {
		/* (The first drawing: how long it took, for the tests and the log.) */
		g_printerr("g4-login: shown %.0f ms after starting\n", (g_get_monotonic_time() / 1e6 - started) * 1000);
		started = 0;
	}
	return FALSE;
}

/* ---- The password field's arrow and Caps Lock ---- */

static gboolean caps_on(void)
{
	return gdk_keymap_get_caps_lock_state(gdk_keymap_get_for_display(gdk_display_get_default()));
}

/* At the field's right end: ⇪ while Caps Lock is on, and once typing starts, an arrow
 * in a circle (a click on it logs in, as Return does). Drawn under the see-through
 * field, as the placeholder is, so they move with it as it shakes. */
static void field_marks(cairo_t *cr)
{
	if (!gtk_widget_get_visible(pass_box))
		return;
	GtkAllocation a;
	gtk_widget_get_allocation(pass_box, &a);
	double x = a.x + a.width - 16, cy = a.y + a.height / 2.;
	cairo_set_source_rgba(cr, 1, 1, 1, .92);
	if (gtk_entry_get_text_length(GTK_ENTRY(pass_box)) && !waiting) {
		cairo_new_path(cr);
		cairo_arc(cr, x, cy, 8.5, 0, 2 * G_PI);
		cairo_set_line_width(cr, 1.4);
		cairo_stroke(cr);
		cairo_set_line_width(cr, 1.6);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
		cairo_move_to(cr, x - 4, cy);
		cairo_line_to(cr, x + 4, cy);
		cairo_move_to(cr, x + 1, cy - 3);
		cairo_line_to(cr, x + 4, cy);
		cairo_line_to(cr, x + 1, cy + 3);
		cairo_stroke(cr);
		x -= 22;
	}
	if (caps_on()) {
		/* ⇪: an arrow over a bar. */
		cairo_new_path(cr);
		cairo_move_to(cr, x, cy - 6);
		cairo_line_to(cr, x + 6, cy);
		cairo_line_to(cr, x + 3, cy);
		cairo_line_to(cr, x + 3, cy + 3);
		cairo_line_to(cr, x - 3, cy + 3);
		cairo_line_to(cr, x - 3, cy);
		cairo_line_to(cr, x - 6, cy);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_rectangle(cr, x - 3, cy + 4.5, 6, 1.8);
		cairo_fill(cr);
	}
}

static void on_changed(GtkEditable *e, gpointer u) { (void)e; (void)u; gtk_widget_queue_draw(win); }
static void on_caps(GdkKeymap *k, gpointer u) { (void)k; (void)u; gtk_widget_queue_draw(win); }
/* A click on the arrow: logging in. */
static gboolean on_field_click(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type == GDK_BUTTON_PRESS && e->button == 1 && gtk_entry_get_text_length(GTK_ENTRY(w)) &&
	    e->x > gtk_widget_get_allocated_width(w) - 28) {
		log_in();
		return TRUE;
	}
	return FALSE;
}

/* ---- Doing things ---- */

static void show_list(void)
{
	listing = TRUE;
	chosen = -2;
	say("");
	gtk_widget_hide(pass_box);
	gtk_widget_hide(name_box);
	gtk_entry_set_text(GTK_ENTRY(pass_box), "");
	set_buttons();
	gtk_widget_grab_focus(win);
	gtk_widget_queue_draw(win);
}

static void choose(int i)
{
	listing = FALSE;
	chosen = i;
	say("");
	set_buttons();
	px = SW / 2 - BOX_W / 2;
	py = (int)face_y() + FACE / 2 + 44 + (i < 0 ? BOX_H + 8 : 0);
	gtk_fixed_move(GTK_FIXED(fixed), pass_box, px, py);
	gtk_entry_set_text(GTK_ENTRY(pass_box), "");
	gtk_widget_show(pass_box);
	if (i < 0) {
		gtk_entry_set_text(GTK_ENTRY(name_box), "");
		gtk_fixed_move(GTK_FIXED(fixed), name_box, px, py - BOX_H - 8);
		gtk_widget_show(name_box);
		gtk_widget_grab_focus(name_box);
	} else {
		gtk_widget_hide(name_box);
		gtk_widget_grab_focus(pass_box);
	}
	gtk_widget_queue_draw(win);
}

static int button_at(double x, double y)
{
	for (int i = 0; i < nbuttons; i++)
		if (fabs(x - button_x(i)) < 40 && y > button_y() - 24 && y < button_y() + 44)
			return i;
	return -1;
}
static int face_at(double x, double y)
{
	for (int i = 0; listing && i < count(); i++)
		if (hypot(x - list_x(i), y - face_y()) < LIST_FACE / 2. + 6 ||
		    (fabs(x - list_x(i)) < LIST_STEP / 2. - 6 && y > face_y() && y < face_y() + LIST_FACE / 2. + 36))
			return i;
	return -1;
}
static void press(int b)
{
	if (b == B_CANCEL)
		show_list();
	else if (b == B_OTHER)
		choose(-1);
	else if (b == B_BACK)
		choose(0);
	else
		power(b == B_SLEEP ? 5 : b == B_RESTART ? 2 : 3);
}
static gboolean on_click(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (e->type != GDK_BUTTON_PRESS || waiting)
		return FALSE;
	int b = button_at(e->x, e->y), f = face_at(e->x, e->y);
	if (b >= 0)
		press(buttons[b]);
	else if (f >= 0)
		choose(f < (int)users->len ? f : -1);
	return FALSE;
}
static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)u;
	int b = button_at(e->x, e->y), f = face_at(e->x, e->y);
	if (b != over || (f >= 0 && f != sel)) {
		over = b;
		if (f >= 0)
			sel = f;
		gtk_widget_queue_draw(w);
	}
	return FALSE;
}
static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	if (listing) {
		if (e->keyval == GDK_KEY_Left || e->keyval == GDK_KEY_Right || e->keyval == GDK_KEY_Tab) {
			sel = (sel + (e->keyval == GDK_KEY_Left ? count() - 1 : 1)) % count();
			gtk_widget_queue_draw(win);
		} else if (e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter || e->keyval == GDK_KEY_space) {
			choose(sel < (int)users->len ? sel : -1);
		} else if (e->keyval == GDK_KEY_Escape && testing) {
			gtk_main_quit();
		}
		return TRUE;
	}
	if (e->keyval == GDK_KEY_Escape) {
		if (users->len > 1)
			show_list();
		else if (testing)
			gtk_main_quit();
		else if (chosen < 0 && users->len)
			choose(0);
		return TRUE;
	}
	/* Return with Shift held logs in too, to the basic session (the entry itself
	 * takes only a plain Return). */
	if ((e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter || e->keyval == GDK_KEY_ISO_Enter) &&
	    (e->state & GDK_SHIFT_MASK) && gtk_widget_has_focus(pass_box)) {
		log_in();
		return TRUE;
	}
	return FALSE;
}
static void on_enter(GtkEntry *e, gpointer u) { (void)e; (void)u; log_in(); }
static void on_name_enter(GtkEntry *e, gpointer u) { (void)e; (void)u; gtk_widget_grab_focus(pass_box); }
static gboolean on_tick(gpointer u)
{
	(void)u;
	read_hardware();
	gtk_widget_queue_draw(win);
	return TRUE;
}

/* With no window manager running, nobody else gives us the keyboard. */
static gboolean take_keyboard(gpointer u)
{
	(void)u;
	GdkWindow *g = gtk_widget_get_window(win);
	Display *d = GDK_WINDOW_XDISPLAY(g);
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	XRaiseWindow(d, GDK_WINDOW_XID(g));
	XSetInputFocus(d, GDK_WINDOW_XID(g), RevertToParent, CurrentTime);
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	return FALSE;
}

/* The wallpaper a person chose, if it is one of the system's. (Under WDM this
 * runs as root, so it opens nothing else a person could point it at; under g4-dm,
 * as its own account, it can't read their home: the system's wallpaper, then.) */
static char *wallpaper_of(const char *home)
{
	g_autofree char *file = g_build_filename(home, ".config/g4linux/wallpaper", NULL);
	char path[300] = "";
	struct stat st;
	int in = open(file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (in < 0)
		return NULL;
	ssize_t n = fstat(in, &st) == 0 && S_ISREG(st.st_mode) ? read(in, path, sizeof path - 1) : 0;
	close(in);
	path[MAX(n, 0)] = 0;
	g_strstrip(path);
	const char *ours = DATA "/wallpapers/";
	if (!g_str_has_prefix(path, ours) || strchr(path + strlen(ours), '/') || !g_file_test(path, G_FILE_TEST_IS_REGULAR))
		return NULL;
	return g_strdup(path);
}

static void find_users(void)
{
	users = g_ptr_array_new();
	struct passwd *p;
	setpwent();
	while ((p = getpwent()) && users->len < MAX_USERS) {
		if (p->pw_uid < 1000 || p->pw_uid >= 60000 || !p->pw_shell || strstr(p->pw_shell, "nologin") || strstr(p->pw_shell, "/false"))
			continue;
		User *v = g_new0(User, 1);
		v->login = g_strdup(p->pw_name);
		g_auto(GStrv) parts = g_strsplit(p->pw_gecos ? p->pw_gecos : "", ",", 2);
		v->name = g_strdup(parts[0] && *parts[0] ? parts[0] : p->pw_name);
		v->wallpaper = wallpaper_of(p->pw_dir);
		v->picture = picture_of(v->login);
		v->soft = soft_wallpaper_of(v->login);
		g_ptr_array_add(users, v);
	}
	endpwent();
}

/* The wallpaper, blurred and dimmed, at a quarter of the screen's size: read at that
 * size (a JPEG decodes at that size, many times faster) and blurred there (as the lock
 * screen does). (System Settings keeps a person's for the login window: --login-wallpaper.) */
static cairo_surface_t *make_soft(const char *file)
{
	int qw = (SW + 3) / 4, qh = (SH + 3) / 4;
	g_autofree char *best = picture_for_screen(file);
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file_at_scale(best, qw * 2, qh * 2, TRUE, NULL);
	cairo_surface_t *small = cairo_image_surface_create(CAIRO_FORMAT_RGB24, qw, qh);
	cairo_t *cr = cairo_create(small);
	cairo_set_source_rgb(cr, .12, .15, .28);
	cairo_paint(cr);
	if (p) {
		double w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), k = MAX(qw / w, qh / h);
		cairo_translate(cr, (qw - w * k) / 2, (qh - h * k) / 2);
		cairo_scale(cr, k, k);
		gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
		cairo_paint(cr);
	}
	cairo_destroy(cr);
	wall = small;
	cairo_surface_t *soft = frost(0, 0, qw, qh, 5, NULL);
	wall = NULL;
	cairo_surface_destroy(small);
	/* Dimmed, a little more at the bottom, so white words read on any wallpaper. */
	cr = cairo_create(soft);
	cairo_pattern_t *dim = cairo_pattern_create_linear(0, 0, 0, qh);
	cairo_pattern_add_color_stop_rgba(dim, 0, 0, 0, .04, .26);
	cairo_pattern_add_color_stop_rgba(dim, .5, 0, 0, .04, .20);
	cairo_pattern_add_color_stop_rgba(dim, 1, 0, 0, .04, .42);
	cairo_set_source(cr, dim);
	cairo_paint(cr);
	cairo_pattern_destroy(dim);
	cairo_destroy(cr);
	return soft;
}

/* ...drawn full size, smooth. */
static cairo_surface_t *full_size(cairo_surface_t *soft)
{
	int qw = cairo_image_surface_get_width(soft), qh = cairo_image_surface_get_height(soft);
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, SH);
	cairo_t *cr = cairo_create(out);
	cairo_scale(cr, (double)SW / qw, (double)SH / qh);
	cairo_set_source_surface(cr, soft, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_paint(cr);
	cairo_destroy(cr);
	return out;
}

/* The login window's background: the first person's wallpaper, as System Settings kept
 * it for them, else (one of the system's) made here, else the system's own. */
static cairo_surface_t *make_back(void)
{
	User *u = users->len ? users->pdata[0] : NULL;
	if (u && u->soft)
		return full_size(u->soft);
	cairo_surface_t *soft = make_soft(u && u->wallpaper ? u->wallpaper : default_wallpaper());
	cairo_surface_t *out = full_size(soft);
	cairo_surface_destroy(soft);
	return out;
}

/* g4-login --login-wallpaper FILE: the wallpaper as the login window shows it, for this
 * screen, a PNG on standard output. (g4-settingsd runs it, as the person, when they
 * change their wallpaper, and gives it to g4-settings-helper to keep.) */
static cairo_status_t to_stdout(void *u, const unsigned char *data, unsigned int len)
{
	(void)u;
	return fwrite(data, 1, len, stdout) == len ? CAIRO_STATUS_SUCCESS : CAIRO_STATUS_WRITE_ERROR;
}

static int login_wallpaper(const char *file)
{
	Display *d = XOpenDisplay(NULL);
	if (d) {
		SW = DisplayWidth(d, DefaultScreen(d));
		SH = DisplayHeight(d, DefaultScreen(d));
		XCloseDisplay(d);
	} else {
		SW = 1024, SH = 768;
	}
	if (!g_file_test(file, G_FILE_TEST_IS_REGULAR)) {
		fprintf(stderr, "g4-login: no such picture: %s\n", file);
		return 1;
	}
	cairo_surface_t *soft = make_soft(file);
	cairo_status_t st = cairo_surface_write_to_png_stream(soft, to_stdout, NULL);
	cairo_surface_destroy(soft);
	return st == CAIRO_STATUS_SUCCESS && fflush(stdout) == 0 ? 0 : 1;
}

/* The blurred wallpaper on the screen at once, before GTK starts (which takes a G4 a
 * while): the root window's background, which the X server shows by itself, until the
 * window (drawn over the same picture) is up. (g4-dm resets the X server at login: none
 * of it reaches the session.) */
static void early_background(void)
{
	Display *d = XOpenDisplay(NULL);
	if (!d)
		return;
	int s = DefaultScreen(d);
	Window r = RootWindow(d, s);
	SW = DisplayWidth(d, s);
	SH = DisplayHeight(d, s);
	back = make_back();
	Pixmap pm = XCreatePixmap(d, r, SW, SH, DefaultDepth(d, s));
	cairo_surface_t *xs = cairo_xlib_surface_create(d, pm, DefaultVisual(d, s), SW, SH);
	cairo_t *cr = cairo_create(xs);
	cairo_set_source_surface(cr, back, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(xs);
	XSetWindowBackgroundPixmap(d, r, pm);
	XClearWindow(d, r);
	XFreePixmap(d, pm);         /* (the background keeps it) */
	XSync(d, False);
	g_printerr("g4-login: the wallpaper shown %.0f ms after starting\n", (g_get_monotonic_time() / 1e6 - started) * 1000);
	XCloseDisplay(d);
}

static GtkWidget *box(void)
{
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_width_chars(GTK_ENTRY(e), 1);     /* (no wider than BOX_W, padding and all) */
	gtk_entry_set_alignment(GTK_ENTRY(e), 0);
	gtk_widget_set_size_request(e, BOX_W, BOX_H);
	gtk_fixed_put(GTK_FIXED(fixed), e, 0, 0);
	return e;
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win,
 * and under any other theme no window of ours goes black for want of a name. */
static void g4_colour_fallback(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

int main(int argc, char **argv)
{
	started = g_get_monotonic_time() / 1e6;
	if (argc == 3 && !strcmp(argv[1], "--login-wallpaper"))
		return login_wallpaper(argv[2]);
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--test"))
			testing = TRUE;
		else if (!strcmp(argv[i], "--g4-dm"))
			g4dm = TRUE;
		else if (!strncmp(argv[i], "-f", 2))
			fd = atoi(argv[i] + 2);
		else if (!strncmp(argv[i], "-d", 2))
			g_setenv("DISPLAY", argv[i] + 2, TRUE);
	}
	if (fd < 0 && !testing) {
		fprintf(stderr, "g4-login is started by the login screen (g4-dm). To try it: g4-login --test\n");
		return 2;
	}
	sample = testing && g_getenv("G4_LOGIN_SAMPLE");
	find_users();
	/* (Trying it with --test on a desktop: its background left alone, unless asked.) */
	if (!testing || g_getenv("G4_LOGIN_EARLY"))
		early_background();
	gdk_set_allowed_backends("x11");
	g_setenv("NO_AT_BRIDGE", "1", TRUE);      /* no accessibility bus at the login screen */
	int none = 1;
	gtk_init(&none, &argv);
	GdkScreen *screen = gdk_screen_get_default();
	GdkWindow *root = gdk_screen_get_root_window(screen);
	SW = gdk_window_get_width(root);
	SH = gdk_window_get_height(root);
	GdkCursor *arrow = gdk_cursor_new_from_name(gdk_display_get_default(), "default");
	if (arrow)
		gdk_window_set_cursor(root, arrow);

	/* The field: Catalina's, a rounded rectangle, frosted, white words. */
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css,
		"entry { background: rgba(255,255,255,.24); border: 1px solid rgba(255,255,255,.34); border-radius: 7px; color: #fff;"
		"  caret-color: #fff; font-family: Inter; font-size: 13px; font-weight: 500; box-shadow: none; padding: 0 44px 0 10px;"
		"  min-height: 26px; }"
		"entry:focus { border-color: rgba(255,255,255,.62); box-shadow: none; }"
		"entry:disabled { color: rgba(255,255,255,.6); background: rgba(255,255,255,.14); }"
		"entry selection { background: rgba(255,255,255,.35); color: #fff; }"
		"entry image { color: #fff; margin: 0; }", -1, NULL);
	gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	if (!back)
		back = make_back();
	read_hardware();

	win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_widget_set_app_paintable(win, TRUE);
	gtk_widget_set_can_focus(win, TRUE);
	gtk_window_set_default_size(GTK_WINDOW(win), SW, SH);
	gtk_widget_set_size_request(win, SW, SH);
	gtk_widget_add_events(win, GDK_BUTTON_PRESS_MASK | GDK_POINTER_MOTION_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(win, "draw", G_CALLBACK(on_draw), NULL);
	g_signal_connect(win, "button-press-event", G_CALLBACK(on_click), NULL);
	g_signal_connect(win, "motion-notify-event", G_CALLBACK(on_motion), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	fixed = gtk_fixed_new();
	gtk_container_add(GTK_CONTAINER(win), fixed);
	name_box = box();      /* (their placeholders: drawn under them, placeholder()) */
	pass_box = box();
	gtk_entry_set_visibility(GTK_ENTRY(pass_box), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(pass_box), GTK_INPUT_PURPOSE_PASSWORD);
	g_object_set(pass_box, "caps-lock-warning", FALSE, NULL);    /* (ours: ⇪, in the field) */
	g_signal_connect(pass_box, "activate", G_CALLBACK(on_enter), NULL);
	g_signal_connect(pass_box, "changed", G_CALLBACK(on_changed), NULL);
	g_signal_connect(pass_box, "button-press-event", G_CALLBACK(on_field_click), NULL);
	g_signal_connect(name_box, "activate", G_CALLBACK(on_name_enter), NULL);
	g_signal_connect(gdk_keymap_get_for_display(gdk_display_get_default()), "state-changed", G_CALLBACK(on_caps), NULL);
	gtk_window_move(GTK_WINDOW(win), 0, 0);
	gtk_widget_show_all(win);
	if (users->len > 1)
		show_list();
	else
		choose(users->len ? 0 : -1);
	take_keyboard(NULL);
	g_timeout_add(400, take_keyboard, NULL);
	g_timeout_add_seconds(10, on_tick, NULL);
	g_unix_signal_add(SIGUSR1, wrong, NULL);
	g_unix_signal_add(SIGUSR2, refused, NULL);   /* (g4-dm only) */
	g_unix_signal_add(SIGTERM, leave, NULL);
	g_unix_signal_add(SIGINT, leave, NULL);
	gtk_main();
	return 0;
}
