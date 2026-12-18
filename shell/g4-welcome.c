/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-welcome: the first time someone logs in, "Welcome" drifts by in the
 * languages G4 Linux's fonts can write, over their wallpaper, frosted, as
 * Mac OS X once greeted its owners. It ends on "Kia ora", from where G4 Linux
 * was made, then the rainbow G4, and melts into the desktop. A click or a key
 * skips it. Its music was made for G4 Linux with ElevenLabs, timed to the
 * greetings (branding/sounds/welcome-music.json).
 *
 *   g4-welcome            (g4-shell runs it once, at the first login, and
 *                          again from the G4 menu's Welcome to G4 Linux)
 */
#include <gtk/gtk.h>
#include <math.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>

#define DATA "/usr/share/g4linux"
static int SW, SH;
#include "glass.h"
#include "volume.h"

static const char *WORDS[] = {
	"Welcome", "Bienvenue", "Willkommen", "Benvenuto", "Bienvenido", "Bem-vindo",
	"Welkom", "Välkommen", "Tervetuloa", "Witamy", "Добро пожаловать", "Καλώς ήρθατε",
	"Hoş geldiniz", "Fáilte", "Croeso", "Aloha", "Haere mai", "Kia ora",
};
#define N_WORDS ((int)G_N_ELEMENTS(WORDS))
#define WORD_MS 1250            /* each greeting's time on screen */
#define FADE_MS 380             /* its fade in, and out */
#define LOGO_MS 2900            /* the G4 */
#define OUT_MS 800              /* melting into the desktop */

static GtkWidget *win;
static cairo_surface_t *back;   /* the wallpaper, frosted and dimmed */
static cairo_surface_t *desk;   /* the desktop underneath, to melt into */
static GdkPixbuf *logo;
static gint64 start, leaving = -1;   /* microseconds */
static GPid music;              /* its music, which ends with it: skipped, it stops */

/* Heard, however the sound was left (turned down, or muted): the welcome plays at
 * the top of the volume, as the menu bar knows it, and puts it back after. */
static snd_mixer_t *mixer;
static snd_mixer_elem_t *master;
static long was_level;
static int was_on = 1;

static void sound_up(void)
{
	if (snd_mixer_open(&mixer, 0) < 0) {
		mixer = NULL;
		return;
	}
	if (snd_mixer_attach(mixer, "default") < 0 || snd_mixer_selem_register(mixer, NULL, NULL) < 0 ||
	    snd_mixer_load(mixer) < 0 || !(master = volume_elem(mixer)))
		return;
	long lo, hi;
	snd_mixer_selem_get_playback_volume_range(master, &lo, &hi);
	if (hi <= lo || snd_mixer_selem_get_playback_volume(master, 0, &was_level) < 0) {
		master = NULL;
		return;
	}
	if (snd_mixer_selem_has_playback_switch(master)) {
		snd_mixer_selem_get_playback_switch(master, 0, &was_on);
		snd_mixer_selem_set_playback_switch_all(master, 1);
	}
	snd_mixer_selem_set_playback_volume_all(master, volume_top(master, lo, hi, volume_has_tas3004_drc(mixer)));
}

static void sound_back(void)
{
	if (master) {
		snd_mixer_selem_set_playback_volume_all(master, was_level);
		if (snd_mixer_selem_has_playback_switch(master))
			snd_mixer_selem_set_playback_switch_all(master, was_on);
	}
	if (mixer)
		snd_mixer_close(mixer);
}

static double ease(double t)
{
	t = CLAMP(t, 0, 1);
	return t * t * (3 - 2 * t);
}

static void text(cairo_t *cr, const char *s, const char *font, double cx, double cy, double alpha,
		 double scale, double fit)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_from_string(font);
	int w, h;
	pango_layout_set_font_description(l, d);
	pango_layout_set_text(l, s, -1);
	pango_layout_get_pixel_size(l, &w, &h);
	double k = MIN(scale, fit / MAX(w, 1));
	cairo_save(cr);
	cairo_translate(cr, cx, cy);
	cairo_scale(cr, k, k);
	cairo_move_to(cr, -w / 2.0, -h / 2.0 + 2.5 / k);
	cairo_set_source_rgba(cr, 0, 0, 0.05, 0.22 * alpha);
	pango_cairo_show_layout(cr, l);
	cairo_move_to(cr, -w / 2.0, -h / 2.0);
	cairo_set_source_rgba(cr, 1, 1, 1, alpha);
	pango_cairo_show_layout(cr, l);
	cairo_restore(cr);
	pango_font_description_free(d);
	g_object_unref(l);
}

/* What the greeting looks like t milliseconds in. */
static void scene(cairo_t *cr, double t)
{
	cairo_set_source_surface(cr, back, 0, 0);
	cairo_paint(cr);
	int i = (int)(t / WORD_MS);
	if (i < N_WORDS) {
		double u = t - i * WORD_MS;
		double in = ease(u / FADE_MS), out = ease((WORD_MS - u) / FADE_MS);
		double a = MIN(in, out);
		/* Each word settles in from a little small and drifts up as it goes. */
		double scale = 0.94 + 0.06 * in + 0.03 * (1 - out);
		double rise = 14 * (u / WORD_MS);
		text(cr, WORDS[i], "Inter Light 104px", SW / 2.0, SH * 0.45 - rise, a, scale, SW * 0.84);
		return;
	}
	double u = t - N_WORDS * WORD_MS, a = ease(u / 700.0);
	if (logo) {
		double lw = gdk_pixbuf_get_width(logo), lh = gdk_pixbuf_get_height(logo);
		cairo_save(cr);
		cairo_translate(cr, (SW - lw) / 2, SH * 0.40 - lh / 2 + 10 * (1 - a));
		gdk_cairo_set_source_pixbuf(cr, logo, 0, 0);
		cairo_paint_with_alpha(cr, a);
		cairo_restore(cr);
		text(cr, "G4 Linux", "Inter Semi-Bold 34px", SW / 2.0, SH * 0.40 + lh / 2 + 44, ease((u - 350) / 700.0), 1, SW);
	} else {
		text(cr, "G4 Linux", "Inter Semi-Bold 72px", SW / 2.0, SH * 0.45, a, 1, SW);
	}
}

static double now_ms(void) { return (g_get_monotonic_time() - start) / 1000.0; }

static gboolean on_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	double t = now_ms();
	scene(cr, leaving < 0 ? t : (leaving - start) / 1000.0);
	if (leaving >= 0 && desk) {
		cairo_set_source_surface(cr, desk, 0, 0);
		cairo_paint_with_alpha(cr, ease((g_get_monotonic_time() - leaving) / 1000.0 / OUT_MS));
	}
	return TRUE;
}

static void leave(void)
{
	if (leaving < 0)
		leaving = g_get_monotonic_time();
}

static gboolean on_tick(GtkWidget *w, GdkFrameClock *c, gpointer u)
{
	(void)c; (void)u;
	double t = now_ms();
	if (leaving < 0 && t > N_WORDS * WORD_MS + LOGO_MS)
		leave();
	if (leaving >= 0 && (g_get_monotonic_time() - leaving) / 1000.0 > OUT_MS) {
		gtk_main_quit();
		return G_SOURCE_REMOVE;
	}
	/* Only the middle of the screen changes, until the end. */
	if (leaving < 0)
		gtk_widget_queue_draw_area(w, 0, SH * 0.18, SW, SH * 0.5);
	else
		gtk_widget_queue_draw(w);
	return G_SOURCE_CONTINUE;
}

static gboolean on_input(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	leave();
	return TRUE;
}

static char *chosen_wallpaper(void)
{
	g_autofree char *f = g_build_filename(g_get_user_config_dir(), "g4linux", "wallpaper", NULL);
	char *file = NULL;
	if (g_file_get_contents(f, &file, NULL, NULL)) {
		g_strstrip(file);
		if (g_file_test(file, G_FILE_TEST_EXISTS))
			return file;
		g_free(file);
	}
	return g_strdup(default_wallpaper());
}

int main(int argc, char **argv)
{
	gdk_set_allowed_backends("x11");
	gtk_init(&argc, &argv);
	GdkWindow *root = gdk_get_default_root_window();
	SW = gdk_window_get_width(root);
	SH = gdk_window_get_height(root);

	/* The desktop as it is now, to melt into at the end. */
	GdkPixbuf *shot = gdk_pixbuf_get_from_window(root, 0, 0, SW, SH);
	if (shot) {
		desk = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, SH);
		cairo_t *cr = cairo_create(desk);
		gdk_cairo_set_source_pixbuf(cr, shot, 0, 0);
		cairo_paint(cr);
		cairo_destroy(cr);
		g_object_unref(shot);
	}
	g_autofree char *file = chosen_wallpaper();
	wall = picture(file);
	back = frost(0, 0, SW, SH, 22, NULL);
	cairo_t *cr = cairo_create(back);
	cairo_pattern_t *dim = cairo_pattern_create_radial(SW / 2.0, SH * 0.45, 0, SW / 2.0, SH * 0.45, SW * 0.75);
	cairo_pattern_add_color_stop_rgba(dim, 0, 0, 0, 0.05, 0.20);
	cairo_pattern_add_color_stop_rgba(dim, 1, 0, 0, 0.05, 0.42);
	cairo_set_source(cr, dim);
	cairo_paint(cr);
	cairo_pattern_destroy(dim);
	cairo_destroy(cr);
	logo = gdk_pixbuf_new_from_file(DATA "/welcome-g4.png", NULL);

	win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_widget_set_app_paintable(win, TRUE);
	gtk_window_set_default_size(GTK_WINDOW(win), SW, SH);
	gtk_widget_set_size_request(win, SW, SH);
	gtk_widget_add_events(win, GDK_BUTTON_PRESS_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(win, "draw", G_CALLBACK(on_draw), NULL);
	g_signal_connect(win, "button-press-event", G_CALLBACK(on_input), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_input), NULL);
	gtk_window_move(GTK_WINDOW(win), 0, 0);
	gtk_widget_show(win);
	gdk_seat_grab(gdk_display_get_default_seat(gdk_display_get_default()), gtk_widget_get_window(win),
		      GDK_SEAT_CAPABILITY_ALL, TRUE, NULL, NULL, NULL, NULL);
	start = g_get_monotonic_time();
	gtk_widget_add_tick_callback(win, on_tick, NULL, NULL);
	g_autofree char *aplay = g_find_program_in_path("aplay");
	if (aplay && g_file_test(DATA "/sounds/welcome.wav", G_FILE_TEST_EXISTS)) {
		sound_up();
		char *chime[] = {aplay, "-q", DATA "/sounds/welcome.wav", NULL};
		g_spawn_async(NULL, chime, NULL, G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
			      NULL, NULL, &music, NULL);
	}
	gtk_main();
	if (music > 0) {
		kill(music, SIGTERM);
		waitpid(music, NULL, 0);
	}
	sound_back();
	return 0;
}
