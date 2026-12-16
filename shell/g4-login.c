/*
 * g4-login: G4 Linux's login window. WDM (the login manager) starts it in
 * place of its own.
 *
 *   g4-login -fFD ...     what WDM runs: the answer goes to file descriptor FD
 *   g4-login --test       try it: shows what it would send, checks nothing
 *
 * What it sends, from WDM's Greet.c: the name and the password, each a length
 * byte and that many bytes; then 0 to log in, or 2 (restart) or 3 (shut down)
 * with another string, then 0. WDM replies with SIGUSR1 if the password is
 * wrong, and SIGTERM when it is time to go.
 *
 * g4-dm (G4 Linux 27's login manager, apps/dm) runs it as "g4-login -f3 --g4-dm",
 * as its own unprivileged account. The protocol is the same, but Shift held is sent
 * as the session's name ("basic"), and g4-dm writes the note for g4-session (this
 * account can't). FD 3 is a socket: when a login is refused for a reason other than
 * the password (locked after too many tries, logins off, an expired password or
 * account), g4-dm sends a byte saying which, then SIGUSR2.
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
#include "glass.h"

typedef struct { char *login, *name, *wallpaper; cairo_surface_t *picture; } User;

static GPtrArray *users;
static int chosen;                 /* which user; -1: typing a name */
static int fd = -1;
static gboolean testing, waiting;
static gboolean g4dm;              /* g4-dm: started with --g4-dm, not by WDM */
static GtkWidget *win, *fixed, *name_box, *pass_box;
static cairo_surface_t *back;
static const char *message = "";
static int px, py;                 /* where the password box is */

#define FACE 92
#define BOX_W 214
#define BOX_H 30

static const double COLOURS[6][6] = {     /* a circle's top and bottom colours */
	{.45, .82, .98, .05, .46, .93}, {.99, .72, .40, .93, .37, .16}, {.60, .88, .45, .18, .62, .30},
	{.86, .56, .90, .52, .22, .62}, {.99, .55, .58, .86, .16, .30}, {.99, .85, .42, .96, .62, .10}};

/* ---- Talking to WDM ---- */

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
	if (waiting || !*who())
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

static void power(int code)
{
	if (testing) {
		g_print("power: %d\n", code);
		gtk_main_quit();
		return;
	}
	put_string("");
	put_string("");
	put_byte(code);
	put_string(code == 2 ? "restart" : "shut down");
	put_byte(0);
}

/* ---- Wrong password: the box shakes its head ---- */

static gboolean shake(gpointer u)
{
	static const int at[] = {-12, 12, -10, 10, -6, 6, -3, 0};
	static guint n;
	(void)u;
	gtk_fixed_move(GTK_FIXED(fixed), pass_box, px + at[n], py);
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
	return !testing;       /* WDM's signal may come again */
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

/* ---- Drawing ---- */

static void text(cairo_t *cr, const char *s, const char *font, double x, double y, double alpha)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_from_string(font);
	int w, h;
	pango_layout_set_font_description(l, d);
	pango_layout_set_text(l, s, -1);
	pango_layout_get_pixel_size(l, &w, &h);
	cairo_set_source_rgba(cr, 0, 0, 0, .30 * alpha);
	cairo_move_to(cr, floor(x - w / 2.), y + 1);
	pango_cairo_show_layout(cr, l);
	cairo_set_source_rgba(cr, 1, 1, 1, alpha);
	cairo_move_to(cr, floor(x - w / 2.), y);
	pango_cairo_show_layout(cr, l);
	pango_font_description_free(d);
	g_object_unref(l);
}

static double face_x(int i) { return SW / 2. + (i - ((int)users->len - 1) / 2.) * 150; }
static double face_y(void) { return SH * .575; }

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

static void face(cairo_t *cr, double x, double y, double r, int i, const char *name, cairo_surface_t *picture)
{
	if (picture) {
		int pw = cairo_image_surface_get_width(picture), ph = cairo_image_surface_get_height(picture);
		cairo_arc(cr, x, y + 1.5, r + 1, 0, 2 * G_PI);
		cairo_set_source_rgba(cr, 0, 0, 0, .22);
		cairo_fill(cr);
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
		cairo_arc(cr, x, y, r - .75, 0, 2 * G_PI);
		cairo_set_source_rgba(cr, 1, 1, 1, .55);
		cairo_set_line_width(cr, 1.5);
		cairo_stroke(cr);
		return;
	}
	const double *c = COLOURS[i % 6];
	cairo_pattern_t *g = cairo_pattern_create_linear(0, y - r, 0, y + r);
	cairo_pattern_add_color_stop_rgb(g, 0, c[0], c[1], c[2]);
	cairo_pattern_add_color_stop_rgb(g, 1, c[3], c[4], c[5]);
	cairo_arc(cr, x, y + 1.5, r + 1, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 0, 0, 0, .22);
	cairo_fill(cr);
	cairo_arc(cr, x, y, r, 0, 2 * G_PI);
	cairo_set_source(cr, g);
	cairo_fill(cr);
	cairo_pattern_destroy(g);
	cairo_arc(cr, x, y, r - .75, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 1, 1, 1, .55);
	cairo_set_line_width(cr, 1.5);
	cairo_stroke(cr);
	gunichar first = g_unichar_toupper(g_utf8_get_char(name));
	char letter[8] = {0};
	g_unichar_to_utf8(first ? first : '?', letter);
	g_autofree char *font = g_strdup_printf("Inter Semi-Bold %dpx", (int)(r * .95));
	text(cr, letter, font, x, y - r * .60, 1);
}

/* The round buttons along the bottom. */
static const struct { const char *label; int what; } BUTTONS[] = {{"Restart", 2}, {"Shut Down", 3}, {"Other…", -1}};
static double button_x(int i) { return SW / 2. + (i - 1) * 92; }
static double button_y(void) { return SH - 74; }
static int over = -1;

static void glyph(cairo_t *cr, int i, double x, double y)
{
	cairo_set_source_rgba(cr, 1, 1, 1, .95);
	cairo_set_line_width(cr, 2);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	if (i == 0) {
		cairo_arc(cr, x, y, 7, -G_PI * .15, G_PI * 1.45);
		cairo_stroke(cr);
		cairo_move_to(cr, x + 10.5, y - 6.5);
		cairo_line_to(cr, x + 8, y + .5);
		cairo_line_to(cr, x + 2.5, y - 4.5);
		cairo_close_path(cr);
		cairo_fill(cr);
	} else if (i == 1) {
		cairo_arc(cr, x, y + .5, 7, -G_PI * .32, G_PI * 1.32);
		cairo_stroke(cr);
		cairo_move_to(cr, x, y - 8.5);
		cairo_line_to(cr, x, y - .5);
		cairo_stroke(cr);
	} else {
		cairo_arc(cr, x, y - 3.5, 3.6, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_arc(cr, x, y + 8.5, 7, G_PI, 2 * G_PI);
		cairo_fill(cr);
	}
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	cairo_set_source_surface(cr, back, 0, 0);
	cairo_paint(cr);

	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree char *day = g_date_time_format(now, "%A %-d %B"), *hour = g_date_time_format(now, "%-I:%M");
	text(cr, day, "Inter Semi-Bold 21px", SW / 2., SH * .105, .88);
	text(cr, hour, "Inter Bold 96px", SW / 2., SH * .125, .88);

	double y = face_y();
	if (chosen >= 0) {
		for (guint i = 0; i < users->len; i++) {
			User *p = users->pdata[i];
			gboolean on = (int)i == chosen;
			face(cr, face_x(i), on ? y : y + 8, on ? FACE / 2. : FACE / 2. - 10, i, p->name, p->picture);
			text(cr, p->name, on ? "Inter Semi-Bold 17px" : "Inter Medium 15px", face_x(i), y + FACE / 2 + 11, on ? 1 : .75);
		}
	} else {
		face(cr, SW / 2., y, FACE / 2., 0, "?", NULL);
		text(cr, "Log in as another user", "Inter Semi-Bold 17px", SW / 2., y + FACE / 2 + 11, 1);
	}
	if (*message)
		text(cr, message, "Inter Medium 14px", SW / 2., py + BOX_H + 12, 1);

	for (int i = 0; i < 3; i++) {
		double x = button_x(i), b = button_y();
		cairo_arc(cr, x, b, 19, 0, 2 * G_PI);
		cairo_set_source_rgba(cr, 1, 1, 1, over == i ? .36 : .20);
		cairo_fill(cr);
		glyph(cr, i, x, b);
		text(cr, i == 2 && chosen < 0 ? "Back" : BUTTONS[i].label, "Inter Medium 13px", x, b + 25, .92);
	}
	return FALSE;
}

/* ---- Doing things ---- */

static void choose(int i)
{
	chosen = i;
	say("");
	int x = i >= 0 ? (int)face_x(i) : SW / 2;
	py = (int)face_y() + FACE / 2 + 42 + (i < 0 ? BOX_H + 8 : 0);
	px = CLAMP(x - BOX_W / 2, 8, SW - BOX_W - 8);
	gtk_fixed_move(GTK_FIXED(fixed), pass_box, px, py);
	gtk_entry_set_text(GTK_ENTRY(pass_box), "");
	if (i < 0) {
		gtk_fixed_move(GTK_FIXED(fixed), name_box, px, py - BOX_H - 8);
		gtk_widget_show(name_box);
		gtk_widget_grab_focus(name_box);
	} else {
		gtk_widget_hide(name_box);
		gtk_widget_grab_focus(pass_box);
	}
}

static int button_at(double x, double y)
{
	for (int i = 0; i < 3; i++)
		if (fabs(x - button_x(i)) < 40 && y > button_y() - 22 && y < button_y() + 44)
			return i;
	return -1;
}
static gboolean on_click(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	int b = button_at(e->x, e->y);
	if (e->type != GDK_BUTTON_PRESS || waiting)
		return FALSE;
	if (b == 2 && users->len)
		choose(chosen < 0 ? 0 : -1);
	else if (b == 0 || b == 1)
		power(BUTTONS[b].what);
	for (guint i = 0; chosen >= 0 && b < 0 && i < users->len; i++)
		if (hypot(e->x - face_x(i), e->y - face_y()) < FACE / 2. + 4)
			choose(i);
	return FALSE;
}
static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)u;
	int b = button_at(e->x, e->y);
	if (b != over) {
		over = b;
		gtk_widget_queue_draw(w);
	}
	return FALSE;
}
static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	if (e->keyval == GDK_KEY_Escape) {
		if (testing)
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
	if (chosen >= 0 && users->len > 1 && (e->keyval == GDK_KEY_Tab || (!gtk_entry_get_text_length(GTK_ENTRY(pass_box))
	    && (e->keyval == GDK_KEY_Left || e->keyval == GDK_KEY_Right)))) {
		choose((chosen + (e->keyval == GDK_KEY_Left ? users->len - 1 : 1)) % users->len);
		return TRUE;
	}
	return FALSE;
}
static void on_enter(GtkEntry *e, gpointer u) { (void)e; (void)u; log_in(); }
static void on_name_enter(GtkEntry *e, gpointer u) { (void)e; (void)u; gtk_widget_grab_focus(pass_box); }
static gboolean on_minute(gpointer u) { (void)u; gtk_widget_queue_draw(win); return TRUE; }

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
 * runs as root, so it opens nothing else a person could point it at.) */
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
	while ((p = getpwent()) && users->len < 5) {
		if (p->pw_uid < 1000 || p->pw_uid >= 60000 || !p->pw_shell || strstr(p->pw_shell, "nologin") || strstr(p->pw_shell, "/false"))
			continue;
		User *v = g_new0(User, 1);
		v->login = g_strdup(p->pw_name);
		g_auto(GStrv) parts = g_strsplit(p->pw_gecos ? p->pw_gecos : "", ",", 2);
		v->name = g_strdup(parts[0] && *parts[0] ? parts[0] : p->pw_name);
		v->wallpaper = wallpaper_of(p->pw_dir);
		v->picture = picture_of(v->login);
		g_ptr_array_add(users, v);
	}
	endpwent();
}

static GtkWidget *box(const char *hint)
{
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(e), hint);
	gtk_entry_set_alignment(GTK_ENTRY(e), .5);
	gtk_widget_set_size_request(e, BOX_W, BOX_H);
	gtk_fixed_put(GTK_FIXED(fixed), e, 0, 0);
	return e;
}

int main(int argc, char **argv)
{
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

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css,
		"entry { background: rgba(255,255,255,.22); border: 1px solid rgba(255,255,255,.38); border-radius: 15px; color: #fff;"
		"  caret-color: #fff; font-family: Inter; font-size: 14px; font-weight: 500; box-shadow: none; padding: 0 14px; min-height: 28px; }"
		"entry:focus { border-color: rgba(255,255,255,.75); box-shadow: none; }"
		"entry:disabled { color: rgba(255,255,255,.6); background: rgba(255,255,255,.14); }"
		"entry selection { background: rgba(255,255,255,.35); color: #fff; }"
		"entry image { color: #fff; }", -1, NULL);
	gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	find_users();
	wall = picture(users->len && ((User *)users->pdata[0])->wallpaper ? ((User *)users->pdata[0])->wallpaper : default_wallpaper());
	back = frost(0, 0, SW, SH, 20, NULL);
	cairo_t *cr = cairo_create(back);
	cairo_pattern_t *dim = cairo_pattern_create_linear(0, 0, 0, SH);
	cairo_pattern_add_color_stop_rgba(dim, 0, 0, 0, .04, .22);
	cairo_pattern_add_color_stop_rgba(dim, .5, 0, 0, .04, .16);
	cairo_pattern_add_color_stop_rgba(dim, 1, 0, 0, .04, .42);
	cairo_set_source(cr, dim);
	cairo_paint(cr);
	cairo_pattern_destroy(dim);
	cairo_destroy(cr);

	win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_widget_set_app_paintable(win, TRUE);
	gtk_window_set_default_size(GTK_WINDOW(win), SW, SH);
	gtk_widget_set_size_request(win, SW, SH);
	gtk_widget_add_events(win, GDK_BUTTON_PRESS_MASK | GDK_POINTER_MOTION_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(win, "draw", G_CALLBACK(on_draw), NULL);
	g_signal_connect(win, "button-press-event", G_CALLBACK(on_click), NULL);
	g_signal_connect(win, "motion-notify-event", G_CALLBACK(on_motion), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	fixed = gtk_fixed_new();
	gtk_container_add(GTK_CONTAINER(win), fixed);
	name_box = box("Name");
	pass_box = box("Password");
	gtk_entry_set_visibility(GTK_ENTRY(pass_box), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(pass_box), GTK_INPUT_PURPOSE_PASSWORD);
	g_signal_connect(pass_box, "activate", G_CALLBACK(on_enter), NULL);
	g_signal_connect(name_box, "activate", G_CALLBACK(on_name_enter), NULL);
	gtk_window_move(GTK_WINDOW(win), 0, 0);
	gtk_widget_show_all(win);
	choose(users->len ? 0 : -1);
	take_keyboard(NULL);
	g_timeout_add(400, take_keyboard, NULL);
	g_timeout_add_seconds(10, on_minute, NULL);
	g_unix_signal_add(SIGUSR1, wrong, NULL);
	g_unix_signal_add(SIGUSR2, refused, NULL);   /* (g4-dm only) */
	g_unix_signal_add(SIGTERM, leave, NULL);
	g_unix_signal_add(SIGINT, leave, NULL);
	gtk_main();
	return 0;
}
