/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-welcome: the film the first time someone logs in.
 *
 * The desktop frosts over: the person's own wallpaper, blurred (on a new Mac, Aoraki at
 * sunset). "Welcome" comes towards you in the languages G4 Linux's fonts can write, one
 * after another, in depth: far away and soft, sharp, then past you; "Croeso", in Welsh,
 * second. They end on "Kia ora", from where G4 Linux was made, and then "Croeso" again,
 * held, light running over it. The rainbow G4, in glass, light running across it; then
 * the title, on the music's arrival: "G4 Linux 27", "Tasman", "Minerale". Last the frost
 * clears, and it's the desktop, the same wallpaper sharp. 33 seconds, cut to its music
 * (welcome-music.json), every beat in branding/sounds/welcome-film.json; the pictures
 * follow the music as it is heard (ALSA's own count of what it has played), so a busy G4
 * never drifts.
 *
 * Drawn on the graphics chip, OpenGL 1.3 with no shaders (as the savers are), thirty
 * frames a second in step with the screen, on the GeForce FX; everything made before the
 * first frame, one picture at the screen's size on the chip. Elsewhere (the Radeons for
 * now, Safe graphics, no 3D) the same film in cairo, gentler.
 *
 * The first time it can't be skipped: clicks and keys do nothing, the pointer is
 * hidden, and nothing comes over it (but the lock screen). From the G4 menu Escape ends
 * it.
 *
 *   g4-welcome              the first login (g4-shell's first-run check)
 *   g4-welcome --replay     from the G4 menu's Welcome to G4 Linux
 *   g4-welcome --still T OUT.png   (tests) the frame at T seconds, as a picture
 *   G4_WELCOME_GL=0|1       (tests) cairo, or OpenGL even on a software renderer
 *   G4_WELCOME_DESK=PIC     (tests) this picture for the desktop
 *   G4_WELCOME_DEBUG=1      how many frames, how many late (and when), the music's clock
 *   G4_WELCOME_SHOT=T:NAME  (tests) at T seconds, what OpenGL drew (NAME-gl.png) and what the
 *                           screen showed (NAME-screen.png)
 *   G4_WELCOME_SILENT=1     (tests) no music (the clock instead)
 *
 * After a first login that played to the end, the Setup Assistant follows
 * (/usr/libexec/g4linux/g4-setup-assistant --after-film, its own business).
 */
#define GL_GLEXT_PROTOTYPES 1
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <GL/gl.h>
#include <GL/glx.h>
#include <GL/glext.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#ifndef GL_TEXTURE_RECTANGLE_ARB
#define GL_TEXTURE_RECTANGLE_ARB 0x84F5
#endif

#define DATA "/usr/share/g4linux"
static int SW, SH;
#include "glass.h"
#include "volume.h"

/* ---- The plan: when everything happens, in seconds of the music ----
 * (branding/sounds/welcome-film.json has the same. The music's sections: 0-8 a quiet
 * glassy intro, 8-19 the pulse building, 19-24 a crystalline shimmer and riser, 24-30
 * the arrival, 30-33 the fade.) */
#define OPEN_END     1.0        /* the desktop frosts over */
#define STILL_UNTIL  1.7        /* (with a compositor: nothing moves till it has handed the screen over) */
#define KIA_IN      16.2        /* "Kia ora", to the front */
#define KIA_OUT     17.9
#define CROESO_IN   17.7        /* then "Croeso" again, held, light running over it */
#define CROESO_OUT  19.4        /* (going as the G4 comes) */
#define G4_IN       19.0        /* the G4, in glass, on the shimmer */
#define G4_SHEEN    22.8        /* light runs across it, up the riser */
#define G4_NAME     24.0        /* the arrival: "G4 Linux 27" */
#define G4_BACK     26.0        /* the G4 draws back to a small mark */
#define TASMAN_IN   26.2        /* "Tasman" */
#define MINERALE_IN 27.3        /* "Minerale", the title held till the fade */
#define TITLES_OUT  30.0        /* the title, the G4 and the motes go (0.55 s): the frosted */
#define OUT_S       0.55        /* wallpaper alone, still, before the melt */
#define MELT_IN     30.6        /* the frost clears into the desktop */
#define MELT_END    32.8
#define PLAN_END    33.0

static const char *WORDS[] = {
	"Welcome", "Croeso", "Bienvenue", "Willkommen", "Benvenuto", "Bienvenido", "Bem-vindo",     /* the intro */
	"Welkom", "Välkommen", "Velkommen", "Tervetuloa", "Witamy", "Добро пожаловать",             /* the pulse */
	"Καλώς ήρθατε", "Hoş geldiniz", "Fáilte", "Aloha", "Haere mai",
};
#define N_WORDS ((int)G_N_ELEMENTS(WORDS))

/* Each greeting: unhurried in the intro, quicker as the pulse builds. */
static double greet_at(int i)
{
	if (i >= N_WORDS)
		return KIA_IN;
	return i < 7 ? 1.9 + i * 0.9 : 8.0 + (i - 7) * 0.745;
}
#define GREET_NEAR 0.45         /* out of the distance; held till the next comes; then past you */
#define GREET_PAST 0.46

/* The six stripes, top to bottom (branding/art/g4shape.py's). */
static const unsigned char STRIPES[6][3] = {
	{97, 187, 70}, {253, 184, 39}, {245, 130, 31}, {224, 58, 62}, {150, 61, 151}, {0, 157, 220},
};

static gboolean replay;
static double stretch = 1;      /* seconds of music to a second of the plan (1: the music made for it) */
static cairo_surface_t *backdrop;       /* the wallpaper, frosted, at the screen's size */
static cairo_surface_t *desk;   /* the desktop as it is, to come out of and go back to */
static double quit_at = -1;     /* Escape (a replay): when */

static double ease(double t)
{
	t = CLAMP(t, 0, 1);
	return t * t * (3 - 2 * t);
}

/* Up over `in` from t0, down to nothing by t1 over `out`. */
static double env(double t, double t0, double in, double t1, double out)
{
	if (t <= t0 || t >= t1)
		return 0;
	return MIN(ease((t - t0) / in), ease((t1 - t) / out));
}

static double now_s(void)
{
	return g_get_monotonic_time() / 1e6;
}

/* Out of the desktop at the start (1 to 0), back into it at the end (0 to 1). */
static double desk_at(double t)
{
	double melt = ease((t - MELT_IN) / (MELT_END - MELT_IN));
	if (quit_at >= 0)
		melt = MAX(melt, ease((now_s() - quit_at) / 0.6));
	return MAX(1 - ease(t / OPEN_END), melt);
}

/* ---- The music: played here, its clock the film's ---- */

static snd_mixer_t *mixer;
static snd_mixer_elem_t *master;
static long was_level;
static int was_on = 1;

/* Heard however the sound was left; put back after. */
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
	mixer = NULL;
	master = NULL;
}

static struct {
	snd_pcm_t *pcm;
	gchar *file;
	const unsigned char *pcm_data;  /* 16-bit, little-endian, interleaved */
	size_t frames;
	unsigned rate, channels;
	GThread *thread;
	GMutex lock;
	double heard, at;               /* seconds of it heard, at this moment */
	gint stop, done, played_out;
} M;

static void alsa_quiet(const char *file, int line, const char *func, int err, const char *fmt, ...)
{
	(void)file; (void)line; (void)func; (void)err; (void)fmt;
}

/* The music, read and the sound card made ready before the first frame (0: none). */
static double music_load(void)
{
	gsize n = 0;
	snd_lib_error_set_handler(alsa_quiet);  /* (no sound card: a silent film, nothing said) */
	if (!g_file_get_contents(DATA "/sounds/welcome.wav", &M.file, &n, NULL))
		return 0;
	const unsigned char *d = (const unsigned char *)M.file;
	if (n < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4))
		return 0;
	unsigned bits = 0, format = 0;
	for (size_t i = 12; i + 8 <= n;) {
		uint32_t len = d[i + 4] | d[i + 5] << 8 | d[i + 6] << 16 | (uint32_t)d[i + 7] << 24;
		if (!memcmp(d + i, "fmt ", 4) && len >= 16 && i + 8 + 16 <= n) {
			format = d[i + 8] | d[i + 9] << 8;
			M.channels = d[i + 10] | d[i + 11] << 8;
			M.rate = d[i + 12] | d[i + 13] << 8 | d[i + 14] << 16 | (uint32_t)d[i + 15] << 24;
			bits = d[i + 22] | d[i + 23] << 8;
		} else if (!memcmp(d + i, "data", 4)) {
			M.pcm_data = d + i + 8;
			if (M.channels)
				M.frames = MIN((size_t)len, n - i - 8) / (2 * M.channels);
			break;
		}
		i += 8 + len + (len & 1);
	}
	if (format != 1 || bits != 16 || !M.channels || M.channels > 8 || !M.rate || !M.frames)
		return 0;
	if (snd_pcm_open(&M.pcm, "default", SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0) {
		M.pcm = NULL;
		return 0;
	}
	snd_pcm_nonblock(M.pcm, 0);
	if (snd_pcm_set_params(M.pcm, SND_PCM_FORMAT_S16, SND_PCM_ACCESS_RW_INTERLEAVED, M.channels, M.rate, 1, 200000) < 0) {
		snd_pcm_close(M.pcm);
		M.pcm = NULL;
		return 0;
	}
	g_mutex_init(&M.lock);
	return (double)M.frames / M.rate;
}

/* Played a little at a time; after each, how much has been heard (written, less what's
 * still waiting in the card), and when. Escape (a replay): half a second down to
 * nothing, then stop. */
static gpointer music_play(gpointer u)
{
	(void)u;
	enum { CHUNK = 1024 };
	int16_t *buf = g_new(int16_t, CHUNK * M.channels);
	size_t at = 0, fade_from = SIZE_MAX, fade_len = M.rate / 2;
	while (at < M.frames) {
		if (fade_from == SIZE_MAX && g_atomic_int_get(&M.stop))
			fade_from = at;
		size_t n = MIN((size_t)CHUNK, M.frames - at);
		const unsigned char *src = M.pcm_data + at * 2 * M.channels;
		for (size_t i = 0; i < n * M.channels; i++) {
			int v = (int16_t)(src[2 * i] | src[2 * i + 1] << 8);
			if (fade_from != SIZE_MAX) {
				double g = 1 - (double)(at + i / M.channels - fade_from) / fade_len;
				v = g > 0 ? (int)(v * g) : 0;
			}
			buf[i] = (int16_t)v;
		}
		snd_pcm_sframes_t w = snd_pcm_writei(M.pcm, buf, n);
		if (w < 0 && snd_pcm_recover(M.pcm, (int)w, 1) == 0)
			continue;
		if (w < 0)
			break;
		at += (size_t)w;
		snd_pcm_sframes_t delay = 0;
		if (snd_pcm_delay(M.pcm, &delay) < 0 || delay < 0)
			delay = 0;
		g_mutex_lock(&M.lock);
		M.heard = (double)((snd_pcm_sframes_t)at - MIN(delay, (snd_pcm_sframes_t)at)) / M.rate;
		M.at = now_s();
		g_mutex_unlock(&M.lock);
		if (fade_from != SIZE_MAX && at >= fade_from + fade_len)
			break;
	}
	if (fade_from != SIZE_MAX) {
		snd_pcm_drop(M.pcm);
	} else {
		snd_pcm_drain(M.pcm);
		if (at >= M.frames)
			g_atomic_int_set(&M.played_out, 1);
	}
	g_free(buf);
	g_atomic_int_set(&M.done, 1);
	return NULL;
}

static double wall_start;

static void music_start(void)
{
	wall_start = now_s();
	if (!M.pcm)
		return;
	sound_up();
	M.thread = g_thread_new("music", music_play, NULL);
}

/* Where the film is: as far as the music has been heard (between the card's counts, by
 * the clock, but never more than a moment ahead of it: if the music is held up, so are
 * the pictures). With no music, by the clock; by the clock from then on, too, once the
 * music has played out (another shorter than the film), or if it hasn't started in a
 * second, or falls a second and a half behind: the film can't be skipped, so it must
 * never stop. Never backwards. */
static double film_clock(void)
{
	static double last, offset;     /* (by the clock: the music's time is the clock's, less this) */
	static gboolean by_clock;
	double wall = now_s() - wall_start, t;
	if (!M.thread || by_clock) {
		t = wall - offset;
	} else {
		g_mutex_lock(&M.lock);
		double heard = M.heard, at = M.at;
		g_mutex_unlock(&M.lock);
		if (g_atomic_int_get(&M.done)) {
			t = g_atomic_int_get(&M.played_out) ? (double)M.frames / M.rate : heard;
			by_clock = TRUE;
			offset = wall - t;
		} else {
			t = heard > 0 ? heard + MIN(now_s() - at, 0.25) : 0;
			if ((heard <= 0 && wall > 1.0) || wall - t > 1.5) {
				by_clock = TRUE;
				offset = wall - t;
				if (g_getenv("G4_WELCOME_DEBUG"))
					g_printerr("g4-welcome: the music is %.1f s behind; timed by the clock from here\n", offset);
			}
		}
	}
	t /= stretch;
	if (t < last)
		t = last;
	return last = t;
}

/* The music's end (with the film's: it has played out; or Escape has faded it), and
 * the sound as it was. A card that has stopped answering isn't waited for. */
static void music_end(void)
{
	if (M.thread) {
		for (int i = 0; i < 60 && !g_atomic_int_get(&M.done); i++)
			g_usleep(25000);
		if (g_atomic_int_get(&M.done)) {
			g_thread_join(M.thread);
			snd_pcm_close(M.pcm);
		} else {
			g_thread_unref(M.thread);       /* (held up in the card: it goes with us) */
		}
		M.thread = NULL;
	} else if (M.pcm) {
		snd_pcm_close(M.pcm);
	}
	M.pcm = NULL;
	sound_back();
}

/* ---- The pictures, made before the first frame ---- */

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

static void make_backgrounds(void)
{
	GdkWindow *root = gdk_get_default_root_window();
	const char *test = g_getenv("G4_WELCOME_DESK");
	GdkPixbuf *shot = test ? gdk_pixbuf_new_from_file_at_scale(test, SW, SH, FALSE, NULL) : gdk_pixbuf_get_from_window(root, 0, 0, SW, SH);
	desk = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, SH);
	cairo_t *cr = cairo_create(desk);
	if (shot) {
		gdk_cairo_set_source_pixbuf(cr, shot, 0, 0);
		g_object_unref(shot);
	} else {
		cairo_set_source_rgb(cr, .12, .15, .28);
	}
	cairo_paint(cr);
	cairo_destroy(cr);
	/* The wallpaper (the person's own; Aoraki on a new Mac), at the screen's size as the
	 * desktop has it, frosted, and a little darker about the middle for the words. */
	g_autofree char *file = chosen_wallpaper();
	wall = picture(file);
	backdrop = frost(0, 0, SW, SH, 22, NULL);
	cr = cairo_create(backdrop);
	cairo_pattern_t *dim = cairo_pattern_create_radial(SW / 2.0, SH * 0.45, 0, SW / 2.0, SH * 0.45, SW * 0.75);
	cairo_pattern_add_color_stop_rgba(dim, 0, 0, 0, 0.05, 0.20);
	cairo_pattern_add_color_stop_rgba(dim, 1, 0, 0, 0.05, 0.42);
	cairo_set_source(cr, dim);
	cairo_paint(cr);
	cairo_pattern_destroy(dim);
	cairo_destroy(cr);
}

/* The G4 as distances from its outline (g4shape.py's letters; the Glass G4 saver's):
 * negative inside, in units (the letters 24 tall), centred, y up. */
static float box(float x, float y, float x0, float y0, float x1, float y1)
{
	float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2, hy = (y1 - y0) / 2;
	float dx = fabsf(x - cx) - hx, dy = fabsf(y - cy) - hy;
	float ox = fmaxf(dx, 0), oy = fmaxf(dy, 0);
	return sqrtf(ox * ox + oy * oy) + fminf(fmaxf(dx, dy), 0);
}

static float round_box(float x, float y, float x0, float y0, float x1, float y1, float r)
{
	return box(x, y, x0 + r, y0 + r, x1 - r, y1 - r) - r;
}

static float letter_g(float x, float y)
{
	const float W = 19, H = 24, T = 4;
	float ring = fmaxf(round_box(x, y, 0, 0, W, H, 8.5f), -round_box(x, y, T, T, W - T, H - T, 4.5f));
	float mouth = box(x, y, W / 2, T + 2, W + 5, H / 2 + .5f);
	float bar = box(x, y, W / 2 + .5f, H / 2 + .5f, W, H / 2 + T);
	return fminf(fmaxf(ring, -mouth), bar);
}

static float letter_4(float x, float y)
{
	const float W = 18, H = 24, T = 4;
	float stem = box(x, y, W - T - 2, 0, W - 2, H);
	float bar = box(x, y, 0, H - 9.5f, W - .5f, H - 9.5f + T);
	float ax = W - T - .5f, ay = .5f, bx = 1, by = H - 9.5f + T / 2;
	float vx = bx - ax, vy = by - ay;
	float t = fminf(fmaxf(((x - ax) * vx + (y - ay) * vy) / (vx * vx + vy * vy), 0), 1);
	float dx = x - (ax + t * vx), dy = y - (ay + t * vy);
	float diag = sqrtf(dx * dx + dy * dy) - T * .47f;
	diag = fmaxf(diag, fmaxf(y - (H - 9.5f + T), x - (W - 2)));
	diag = fmaxf(diag, fmaxf(-y, -x));
	return fminf(fminf(stem, bar), diag);
}

static float g4(float X, float Y)
{
	float x = X + 21, y = 12 - Y;
	return fminf(letter_g(x, y), letter_4(x - 24, y));
}

/* The rainbow G4, U pixels to a unit, with a clear border (46 by 28 units): in colour,
 * as glass (premultiplied), or just its shape (A8). */
static cairo_surface_t *g4_mark(double U, gboolean shape)
{
	int W = (int)ceil(46 * U), H = (int)ceil(28 * U);
	cairo_surface_t *s = cairo_image_surface_create(shape ? CAIRO_FORMAT_A8 : CAIRO_FORMAT_ARGB32, W, H);
	cairo_surface_flush(s);
	unsigned char *data = cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s);
	for (int py = 0; py < H; py++)
		for (int px = 0; px < W; px++) {
			float X = (px + .5f - W / 2.0f) / U, Y = (H / 2.0f - (py + .5f)) / U;
			float cov = fminf(fmaxf(.5f - g4(X, Y) * U, 0), 1);
			if (shape) {
				data[py * stride + px] = (unsigned char)(cov * 255 + .5f);
				continue;
			}
			int band = (int)((12 - Y) / 4);
			band = band < 0 ? 0 : band > 5 ? 5 : band;
			/* Glass: its edges bevelled, bright where they face the light (top left),
			 * darker away from it, and a gloss over the top of each letter. */
			float c[3] = {STRIPES[band][0], STRIPES[band][1], STRIPES[band][2]};
			float d = -g4(X, Y), B = 1.5f;
			if (cov > 0 && d < B) {
				float e = .05f, gx = g4(X + e, Y) - g4(X - e, Y), gy = g4(X, Y + e) - g4(X, Y - e);
				float n = sqrtf(gx * gx + gy * gy);
				if (n > 0) {
					float facing = (gx * -.6f + gy * .8f) / n, k = 1 - fmaxf(d, 0) / B;
					k *= k;
					for (int j = 0; j < 3; j++)
						c[j] = facing > 0 ? c[j] + (255 - c[j]) * .62f * facing * k : c[j] * (1 + .38f * facing * k);
				}
			}
			float gloss = .16f * fmaxf(0, 1 - fabsf(Y - 6.5f) / 5.5f);
			for (int j = 0; j < 3; j++)
				c[j] = fminf(255, c[j] + (255 - c[j]) * gloss);
			uint32_t a = (uint32_t)(cov * 255 + .5f);
			uint32_t r = (uint32_t)c[0] * a / 255, g = (uint32_t)c[1] * a / 255, b = (uint32_t)c[2] * a / 255;
			((uint32_t *)(data + py * stride))[px] = a << 24 | r << 16 | g << 8 | b;
		}
	cairo_surface_mark_dirty(s);
	return s;
}

/* Words, as their shape (A8), with room round them for a glow. */
#define PAD 18
static cairo_surface_t *words(const char *s, const char *font, int spacing)
{
	cairo_surface_t *probe = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
	cairo_t *pc = cairo_create(probe);
	PangoLayout *l = pango_cairo_create_layout(pc);
	PangoFontDescription *d = pango_font_description_from_string(font);
	pango_layout_set_font_description(l, d);
	pango_layout_set_text(l, s, -1);
	if (spacing) {
		PangoAttrList *at = pango_attr_list_new();
		pango_attr_list_insert(at, pango_attr_letter_spacing_new(spacing * PANGO_SCALE));
		pango_layout_set_attributes(l, at);
		pango_attr_list_unref(at);
	}
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_A8, w + 2 * PAD, h + 2 * PAD);
	cairo_t *cr = cairo_create(out);
	cairo_move_to(cr, PAD, PAD);
	pango_cairo_update_layout(cr, l);
	cairo_set_source_rgba(cr, 1, 1, 1, 1);
	pango_cairo_show_layout(cr, l);
	cairo_destroy(cr);
	pango_font_description_free(d);
	g_object_unref(l);
	cairo_destroy(pc);
	cairo_surface_destroy(probe);
	return out;
}

/* A soft copy of a shape (A8), at half size: for words far away, glows and shadows. */
static cairo_surface_t *soft(cairo_surface_t *a8, int r)
{
	int W = cairo_image_surface_get_width(a8), H = cairo_image_surface_get_height(a8);
	int w = (W + 1) / 2, h = (H + 1) / 2;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_A8, w, h);
	cairo_t *cr = cairo_create(s);
	cairo_scale(cr, .5, .5);
	cairo_set_source_surface(cr, a8, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_flush(s);
	unsigned char *p = cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s);
	int *tmp = g_new(int, MAX(w, h));
	for (int pass = 0; pass < 3; pass++) {
		for (int y = 0; y < h; y++) {           /* across */
			int sum = 0, n = 2 * r + 1;
			for (int i = -r; i <= r; i++)
				sum += p[y * stride + CLAMP(i, 0, w - 1)];
			for (int x = 0; x < w; x++) {
				tmp[x] = sum / n;
				sum += p[y * stride + CLAMP(x + r + 1, 0, w - 1)] - p[y * stride + CLAMP(x - r, 0, w - 1)];
			}
			for (int x = 0; x < w; x++)
				p[y * stride + x] = (unsigned char)tmp[x];
		}
		for (int x = 0; x < w; x++) {           /* and down */
			int sum = 0, n = 2 * r + 1;
			for (int i = -r; i <= r; i++)
				sum += p[CLAMP(i, 0, h - 1) * stride + x];
			for (int y = 0; y < h; y++) {
				tmp[y] = sum / n;
				sum += p[CLAMP(y + r + 1, 0, h - 1) * stride + x] - p[CLAMP(y - r, 0, h - 1) * stride + x];
			}
			for (int y = 0; y < h; y++)
				p[y * stride + x] = (unsigned char)tmp[y];
		}
	}
	g_free(tmp);
	cairo_surface_mark_dirty(s);
	return s;
}

/* Everything with words in it, in the order of WORDS, then the rest. */
enum { T_KIA = N_WORDS, T_CROESO, T_NAME, T_TASMAN, T_MINERALE, N_TEXTS };
static cairo_surface_t *text_pic[N_TEXTS], *text_soft[N_TEXTS], *text_shadow[N_TEXTS];

/* A shadow from a soft shape: black, in colour (premultiplied), drawn as the G4 is. (On the
 * GeForce FX a dark colour times a shape-only texture came out white: so not that way.) */
static cairo_surface_t *shadow_of(cairo_surface_t *a8)
{
	int w = cairo_image_surface_get_width(a8), h = cairo_image_surface_get_height(a8);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	cairo_surface_flush(s);
	cairo_surface_flush(a8);
	const unsigned char *src = cairo_image_surface_get_data(a8);
	unsigned char *dst = cairo_image_surface_get_data(s);
	int ss = cairo_image_surface_get_stride(a8), ds = cairo_image_surface_get_stride(s);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			((uint32_t *)(dst + y * ds))[x] = (uint32_t)src[y * ss + x] << 24;
	cairo_surface_mark_dirty(s);
	return s;
}

/* (Inter here: Regular, Medium, Semi-Bold, Bold.) */
static void make_texts(void)
{
	double k = SH / 768.0;                  /* (the 12-inch's screen is the measure) */
	char f[64];
	for (int i = 0; i < N_TEXTS; i++) {
		const char *s, *font;
		int spacing = 0, size;
		if (i < N_WORDS) {
			s = WORDS[i]; font = "Inter"; size = 96;
		} else switch (i) {
		case T_KIA: s = "Kia ora"; font = "Inter"; size = 124; break;
		case T_CROESO: s = "Croeso"; font = "Inter"; size = 124; break;
		case T_NAME: s = "G4 Linux 27"; font = "Inter Semi-Bold"; size = 50; spacing = 1; break;
		case T_TASMAN: s = "Tasman"; font = "Inter"; size = 120; spacing = 2; break;
		default: s = "MINERALE"; font = "Inter Medium"; size = 21; spacing = 10; break;
		}
		snprintf(f, sizeof f, "%s %dpx", font, (int)(size * k + .5));
		text_pic[i] = words(s, f, (int)(spacing * k + .5));
		text_soft[i] = soft(text_pic[i], 4);
		text_shadow[i] = shadow_of(text_soft[i]);
	}
}

/* Where the words go. */
#define TEXT_Y   (SH * 0.46)

/* Where the G4 is (its centre, and its letters' height) at t: rising, then drawing back
 * to a small mark over the title. */
static void g4_place(double t, double *x, double *y, double *z, double *h, double *turn)
{
	double k = SH / 768.0, big = 180 * k, small = 66 * k;
	double rise = ease((t - G4_IN) / 1.6), back_ = ease((t - G4_BACK) / 1.1);
	*x = SW / 2.0;
	*y = SH * 0.42 + 40 * k * (1 - rise) + (SH * 0.31 - SH * 0.42) * back_;
	*z = -200 * (1 - rise);
	*h = big + (small - big) * back_;
	*turn = 20 * (1 - rise) + 2.5 * sin((t - G4_IN) * 0.8) * (1 - back_);
}

/* ================================================================================== */
/* ---- With OpenGL ---- */

static Display *dpy;
static Window xwin;
static GLXContext ctx;
static gboolean gl_save(const char *out);
static void screen_shot(const char *out);
static gboolean composited;     /* a compositor draws the screen: the film fades as a window */

typedef struct {
	GLuint id;
	int w, h;               /* in its own pixels */
	GLenum target;
} Tex;

static Tex t_back, t_desk, t_mark, t_mark_shape, t_mark_soft, t_mark_shadow, t_sheen, t_mote;
static Tex t_text[N_TEXTS], t_text_soft[N_TEXTS], t_text_shadow[N_TEXTS];

static Tex upload(cairo_surface_t *s, gboolean rect)
{
	Tex t = {0, cairo_image_surface_get_width(s), cairo_image_surface_get_height(s), rect ? GL_TEXTURE_RECTANGLE_ARB : GL_TEXTURE_2D};
	cairo_surface_flush(s);
	cairo_format_t fmt = cairo_image_surface_get_format(s);
	int stride = cairo_image_surface_get_stride(s);
	glGenTextures(1, &t.id);
	glBindTexture(t.target, t.id);
	glTexParameteri(t.target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(t.target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(t.target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(t.target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	if (fmt == CAIRO_FORMAT_A8) {
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
		glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
		glTexImage2D(t.target, 0, GL_ALPHA8, t.w, t.h, 0, GL_ALPHA, GL_UNSIGNED_BYTE, cairo_image_surface_get_data(s));
	} else if (g_strcmp0(g_getenv("G4_WELCOME_UPLOAD"), "bytes") == 0) {
		/* (Tests: as bytes, R G B A, whatever the processor.) */
		const unsigned char *src = cairo_image_surface_get_data(s);
		unsigned char *px = g_malloc((size_t)t.w * t.h * 4);
		for (int y = 0; y < t.h; y++)
			for (int x = 0; x < t.w; x++) {
				uint32_t v = ((const uint32_t *)(src + (size_t)y * stride))[x];
				unsigned char *d = px + ((size_t)y * t.w + x) * 4;
				d[0] = v >> 16; d[1] = v >> 8; d[2] = v; d[3] = fmt == CAIRO_FORMAT_RGB24 ? 255 : v >> 24;
			}
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		glTexImage2D(t.target, 0, fmt == CAIRO_FORMAT_RGB24 ? GL_RGB8 : GL_RGBA8, t.w, t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
		g_free(px);
	} else {
		/* (cairo's 32-bit pixels are words, ARGB in the processor's own order:
		 * BGRA as 8_8_8_8_REV reads them so on the G4 and on a PC alike.) */
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
		glTexImage2D(t.target, 0, fmt == CAIRO_FORMAT_RGB24 ? GL_RGB8 : GL_RGBA8, t.w, t.h, 0, GL_BGRA,
			     GL_UNSIGNED_INT_8_8_8_8_REV, cairo_image_surface_get_data(s));
	}
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	GLenum err = glGetError();
	if (g_getenv("G4_WELCOME_DEBUG") && (err || t.w * t.h > 200000)) {
		GLint iw = 0, ih = 0, ifmt = 0;
		glGetTexLevelParameteriv(t.target, 0, GL_TEXTURE_WIDTH, &iw);
		glGetTexLevelParameteriv(t.target, 0, GL_TEXTURE_HEIGHT, &ih);
		glGetTexLevelParameteriv(t.target, 0, GL_TEXTURE_INTERNAL_FORMAT, &ifmt);
		g_printerr("g4-welcome: texture %dx%d (cairo format %d): GL error 0x%x; on the chip %dx%d, format 0x%x\n",
			   t.w, t.h, (int)fmt, err, iw, ih, ifmt);
	}
	return t;
}

/* A soft light (the motes, the dimming, the bloom) and the band of light that runs over
 * glass (the sheen). */
static void make_lights(void)
{
	cairo_surface_t *m = cairo_image_surface_create(CAIRO_FORMAT_A8, 64, 64);
	cairo_surface_flush(m);
	unsigned char *p = cairo_image_surface_get_data(m);
	int st = cairo_image_surface_get_stride(m);
	for (int y = 0; y < 64; y++)
		for (int x = 0; x < 64; x++) {
			double dx = (x + .5 - 32) / 32, dy = (y + .5 - 32) / 32, d2 = dx * dx + dy * dy;
			p[y * st + x] = (unsigned char)(255 * exp(-d2 * 4.5) * (d2 < 1 ? 1 : 0));
		}
	cairo_surface_mark_dirty(m);
	t_mote = upload(m, FALSE);
	cairo_surface_destroy(m);
	cairo_surface_t *b = cairo_image_surface_create(CAIRO_FORMAT_A8, 128, 1);
	cairo_surface_flush(b);
	p = cairo_image_surface_get_data(b);
	for (int x = 0; x < 128; x++) {
		double u = (x + .5) / 128 - .5;
		p[x] = (unsigned char)(255 * exp(-u * u * 40) * (x > 0 && x < 127 ? 1 : 0));
	}
	cairo_surface_mark_dirty(b);
	t_sheen = upload(b, FALSE);
	cairo_surface_destroy(b);
}

static void use(GLenum unit, const Tex *t)
{
	glActiveTexture(unit);
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
	if (t) {
		glEnable(t->target);
		glBindTexture(t->target, t->id);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	}
}

static void units_off(void)
{
	use(GL_TEXTURE1, NULL);
	use(GL_TEXTURE0, NULL);
}

/* Flat on the screen, in its pixels. */
static void flat(void)
{
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrtho(0, SW, SH, 0, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
}

/* In depth: the plane z = 0 is the screen's pixels (y down); nearer is z > 0. The camera
 * drifts a little, slowly, and comes to rest with the backdrop. */
#define CAM 1500.0
static void deep(double t)
{
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	double n = 200, f = 4000;
	glFrustum(-SW / 2.0 * n / CAM, SW / 2.0 * n / CAM, SH / 2.0 * n / CAM, -SH / 2.0 * n / CAM, n, f);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	double still = 1 - ease((t - 26) / 3.5);
	glTranslated(0, 0, -CAM);
	glRotated(0.6 * sin(t * 0.21) * still, 0, 1, 0);
	glRotated(0.4 * sin(t * 0.17 + 1) * still, 1, 0, 0);
	glTranslated(-SW / 2.0 + 6 * sin(t * 0.13) * still, -SH / 2.0 + 4 * sin(t * 0.11) * still, 0);
}

/* A picture centred at x, y, z, w by h (its texture's coordinates: rectangles in pixels). */
static void quad(const Tex *t, double x, double y, double z, double w, double h)
{
	double u1 = t->target == GL_TEXTURE_RECTANGLE_ARB ? t->w : 1, v1 = t->target == GL_TEXTURE_RECTANGLE_ARB ? t->h : 1;
	glBegin(GL_QUADS);
	glTexCoord2d(0, 0); glVertex3d(x - w / 2, y - h / 2, z);
	glTexCoord2d(u1, 0); glVertex3d(x + w / 2, y - h / 2, z);
	glTexCoord2d(u1, v1); glVertex3d(x + w / 2, y + h / 2, z);
	glTexCoord2d(0, v1); glVertex3d(x - w / 2, y + h / 2, z);
	glEnd();
}

/* Light running across glass: a slanted band, at pos (0 the left edge, 1 the right),
 * only where the shape is. */
static void sheen(const Tex *shape, double x, double y, double z, double w, double h, double pos, double a)
{
	if (a <= 0.003 || pos < -.6 || pos > 1.6)
		return;
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	use(GL_TEXTURE0, shape);
	use(GL_TEXTURE1, &t_sheen);
	glColor4d(1, 1, 1, a);
	double band = .28, slant = .22;
	double u[4] = {(0 - pos) / band + .5, (1 - pos) / band + .5, (1 - pos + slant) / band + .5, (0 - pos + slant) / band + .5};
	double sw_ = shape->w, sh_ = shape->h;
	glBegin(GL_QUADS);
	glMultiTexCoord2d(GL_TEXTURE0, 0, 0); glMultiTexCoord2d(GL_TEXTURE1, u[0], .5); glVertex3d(x - w / 2, y - h / 2, z);
	glMultiTexCoord2d(GL_TEXTURE0, sw_, 0); glMultiTexCoord2d(GL_TEXTURE1, u[1], .5); glVertex3d(x + w / 2, y - h / 2, z);
	glMultiTexCoord2d(GL_TEXTURE0, sw_, sh_); glMultiTexCoord2d(GL_TEXTURE1, u[2], .5); glVertex3d(x + w / 2, y + h / 2, z);
	glMultiTexCoord2d(GL_TEXTURE0, 0, sh_); glMultiTexCoord2d(GL_TEXTURE1, u[3], .5); glVertex3d(x - w / 2, y + h / 2, z);
	glEnd();
	units_off();
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

/* Glass type: a soft shadow under it, a glow round it, the letters (soft when far, sharp
 * at the screen), and light running across them. */
static void glass_words(int i, double x, double y, double z, double a, double sx, double sheen_pos)
{
	if (a <= 0.003)
		return;
	Tex *s = &t_text[i], *b = &t_text_soft[i], *sh = &t_text_shadow[i];
	double w = s->w * sx, h = s->h;
	double blur = CLAMP(z < 0 ? -z / 260.0 : z / 420.0, 0, 0.92);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);              /* the shadow (premultiplied) */
	use(GL_TEXTURE0, sh);
	double d = 0.40 * a;
	glColor4d(d, d, d, d);
	quad(sh, x, y + 4, z, w, h);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	glColor4d(1, 0.94, 0.86, 0.10 * a * (1 - blur * .4));    /* the glow */
	quad(b, x, y, z, w, h);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	if (blur > 0.02) {
		glColor4d(1, 1, 1, 0.95 * a * blur);
		quad(b, x, y, z, w, h);
	}
	use(GL_TEXTURE0, s);
	glColor4d(1, 1, 1, 0.96 * a * (1 - blur));
	quad(s, x, y, z, w, h);
	units_off();
	sheen(s, x, y, z, w, h, sheen_pos, 0.55 * a * (1 - blur));
}

/* The motes: soft lights drifting up through the air, faintly the stripes' colours;
 * glinting with the music's glass, brightest on the arrival. */
#define N_MOTES 48
static struct { double x, y, z, vx, vy, size, phase; int band; } motes[N_MOTES];

static void make_motes(void)
{
	GRand *r = g_rand_new_with_seed(27);
	for (int i = 0; i < N_MOTES; i++) {
		motes[i].x = g_rand_double_range(r, -SW * .2, SW * 1.2);
		motes[i].y = g_rand_double_range(r, -SH * .2, SH * 1.2);
		motes[i].z = g_rand_double_range(r, -900, 350);
		motes[i].vx = g_rand_double_range(r, -9, 9);
		motes[i].vy = g_rand_double_range(r, 8, 26);
		motes[i].size = g_rand_double_range(r, 6, 26);
		motes[i].phase = g_rand_double_range(r, 0, 6.28);
		motes[i].band = g_rand_int_range(r, 0, 6);
	}
	g_rand_free(r);
}

static void draw_motes(double t, double light)
{
	if (light <= 0.003)
		return;
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	use(GL_TEXTURE0, &t_mote);
	glBegin(GL_QUADS);
	for (int i = 0; i < N_MOTES; i++) {
		double span = SH * 1.4;
		double y = fmod(motes[i].y - motes[i].vy * t + span * 10, span) - SH * .2;
		double x = motes[i].x + motes[i].vx * t + 14 * sin(t * .4 + motes[i].phase);
		double z = motes[i].z, s = motes[i].size * (1 + .15 * sin(t * 1.3 + motes[i].phase));
		double tw = .5 + .5 * sin(t * 2.1 + motes[i].phase * 3);
		const unsigned char *c = STRIPES[motes[i].band];
		double depth = CLAMP((z + 900) / 1250, 0, 1);         /* (the near ones brighter) */
		glColor4d(.75 + .25 * c[0] / 255.0, .75 + .25 * c[1] / 255.0, .75 + .25 * c[2] / 255.0,
			  light * tw * (.08 + .22 * depth));
		glTexCoord2d(0, 0); glVertex3d(x - s, y - s, z);
		glTexCoord2d(1, 0); glVertex3d(x + s, y - s, z);
		glTexCoord2d(1, 1); glVertex3d(x + s, y + s, z);
		glTexCoord2d(0, 1); glVertex3d(x - s, y + s, z);
	}
	glEnd();
	units_off();
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

/* The G4 in glass at (x, y, z), its letters h pixels tall, turned `turn` degrees, with
 * light running across it. */
static void glass_g4(double x, double y, double z, double h, double turn, double a, double sheen_pos)
{
	if (a <= 0.003)
		return;
	double qh = h * 28 / 24.0, qw = qh * t_mark.w / t_mark.h;     /* (the picture has a border) */
	glPushMatrix();
	glTranslated(x, y, z);
	glRotated(turn, 0, 1, 0);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);                 /* its shadow, */
	use(GL_TEXTURE0, &t_mark_shadow);
	double d = 0.35 * a;
	glColor4d(d, d, d, d);
	quad(&t_mark_shadow, 0, h * .03, 0, qw, qh);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);                           /* its glow, */
	use(GL_TEXTURE0, &t_mark_soft);
	glColor4d(1, 1, 1, 0.14 * a);
	quad(&t_mark_soft, 0, 0, 0, qw * 1.03, qh * 1.06);
	glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);                 /* the glass G4 (premultiplied), */
	use(GL_TEXTURE0, &t_mark);
	glColor4d(a, a, a, a);
	quad(&t_mark, 0, 0, 0, qw, qh);
	units_off();
	sheen(&t_mark_shape, 0, 0, 0, qw, qh, sheen_pos, 0.75 * a);  /* and the light across it */
	glPopMatrix();
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

/* The frosted wallpaper, a little larger than the screen and drifting slowly, settling
 * to exactly the screen (as the desktop has it) by 29.5 s. One quad, as the compositor
 * draws its windows. */
static void draw_backdrop(double t)
{
	double p = ease(t / 29.5), zoom = 1 + 0.035 * (1 - p);
	double dx = 9 * sin(t * 0.09) * (1 - p), dy = 6 * sin(t * 0.07 + 1) * (1 - p);
	double w = SW * zoom, h = SH * zoom;
	use(GL_TEXTURE0, &t_back);
	glColor4d(1, 1, 1, 1);
	glBegin(GL_QUADS);
	glTexCoord2d(0, 0); glVertex2d(SW / 2.0 - w / 2 + dx, SH / 2.0 - h / 2 + dy);
	glTexCoord2d(t_back.w, 0); glVertex2d(SW / 2.0 + w / 2 + dx, SH / 2.0 - h / 2 + dy);
	glTexCoord2d(t_back.w, t_back.h); glVertex2d(SW / 2.0 + w / 2 + dx, SH / 2.0 + h / 2 + dy);
	glTexCoord2d(0, t_back.h); glVertex2d(SW / 2.0 - w / 2 + dx, SH / 2.0 + h / 2 + dy);
	glEnd();
	units_off();
}

static void screen_pic(const Tex *t, double a)
{
	use(GL_TEXTURE0, t);
	glColor4d(1, 1, 1, a);
	quad(t, SW / 2.0, SH / 2.0, 0, SW, SH);
	units_off();
}

static void gl_frame(double t)
{
	double k = SH / 768.0;
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	flat();
	glDisable(GL_BLEND);
	draw_backdrop(t);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	/* The arrival: a bloom of warm light, about the G4. */
	double bloom = 0.18 * MIN(ease((t - (G4_NAME - 0.25)) / 0.25), 1 - ease((t - G4_NAME) / 1.4));
	if (bloom > 0.003) {
		glBlendFunc(GL_SRC_ALPHA, GL_ONE);
		use(GL_TEXTURE0, &t_mote);
		glColor4d(1, .9, .75, bloom);
		quad(&t_mote, SW / 2.0, SH * 0.42, 0, SW * 1.6, SH * 1.4);
		units_off();
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	}

	deep(t);
	double glint = (0.5 + 0.2 * ease((t - 8) / 4) + 0.3 * ease((t - G4_IN) / 2) + 0.3 * env(t, G4_NAME - .2, .4, 29, 1.5)) *
		       (1 - ease((t - TITLES_OUT) / OUT_S)) * ease((t - STILL_UNTIL) / 1.5);
	draw_motes(t, glint);

	/* The greetings, out of the distance towards you, one after another. */
	for (int i = 0; i < N_WORDS; i++) {
		double t0 = greet_at(i), hold = greet_at(i + 1) - t0, u = t - t0;
		if (u <= 0 || u >= hold + GREET_PAST)
			continue;
		double z;
		if (u < GREET_NEAR)                     /* out of the distance, slowing */
			z = -620 * pow(1 - u / GREET_NEAR, 2.2);
		else if (u < hold)                      /* held, drifting gently nearer */
			z = 36 * (u - GREET_NEAR) / (hold - GREET_NEAR);
		else                                    /* and past you, quickening */
			z = 36 + 900 * pow((u - hold) / GREET_PAST, 1.6);
		double a = MIN(ease(u / 0.3), 1 - ease((u - hold) / 0.3));
		double side = (i % 2 ? 1 : -1) * 20 * k, lift = (i % 3 - 1) * 9 * k;
		glass_words(i, SW / 2.0 + side, TEXT_Y + lift - 10 * k * u, z, a, 1, -1);
	}
	/* "Kia ora": comes to the front, and stays, light running over it. */
	if (t > KIA_IN && t < KIA_OUT) {
		double in = ease((t - KIA_IN) / 0.8), a = env(t, KIA_IN, 0.5, KIA_OUT, 0.45);
		double z = -260 * (1 - in) + 160 * ease((t - (KIA_OUT - 0.45)) / 0.45);   /* (then past you) */
		glass_words(T_KIA, SW / 2.0, TEXT_Y, z, a, 1, -1);
	}
	/* "Croeso", the last word: out of the distance as Kia ora passes, held, the light
	 * running over it, and going forward as the G4 comes up behind it. */
	if (t > CROESO_IN && t < CROESO_OUT) {
		double in = ease((t - CROESO_IN) / 0.8), a = env(t, CROESO_IN, 0.5, CROESO_OUT, 0.4);
		double z = -320 * (1 - in) + 160 * ease((t - (CROESO_OUT - 0.4)) / 0.4);
		glass_words(T_CROESO, SW / 2.0, TEXT_Y, z, a, 1, (t - CROESO_IN - 0.55) / 0.9);
	}
	/* The G4, in glass, and at the arrival its name. */
	double out = 1 - ease((t - TITLES_OUT) / OUT_S);
	if (t > G4_IN && out > 0) {
		double x, y, z, h, turn;
		g4_place(t, &x, &y, &z, &h, &turn);
		glass_g4(x, y, z, h, turn, ease((t - G4_IN) / 1.0) * out, (t - G4_SHEEN) / 1.2);
		double na = env(t, G4_NAME, 0.6, G4_BACK + 0.3, 0.5), settle = ease((t - G4_NAME) / 1.2);
		glass_words(T_NAME, SW / 2.0, SH * 0.42 + 132 * k - 5 * k * settle, 0, na, 1.06 - 0.06 * settle,
			    (t - G4_NAME - 0.5) / 1.2);
	}
	/* The title, held on the arrival till the fade. */
	if (t > TASMAN_IN && out > 0) {
		double in = ease((t - TASMAN_IN) / 1.2);
		glass_words(T_TASMAN, SW / 2.0, SH * 0.48, -150 * (1 - in), in * out, 1.05 - 0.05 * in, (t - TASMAN_IN - 1.2) / 1.4);
		double m = ease((t - MINERALE_IN) / 1.0);
		glass_words(T_MINERALE, SW / 2.0, SH * 0.48 + 84 * k, 0, m * out, 1.12 - 0.12 * m, (t - MINERALE_IN - 0.8) / 1.0);
	}

	/* Without a compositor, the desktop itself at each end (with one, the window fades). */
	if (!composited) {
		flat();
		double d = desk_at(t);
		if (d > 0.003)
			screen_pic(&t_desk, d);
	}
}

static void set_opacity(double o)
{
	static long last = -1;
	long v = (long)(CLAMP(o, 0, 1) * 1000);
	if (v == last)
		return;
	last = v;
	static Atom a;                          /* (asked once: no round trip to X each frame) */
	if (!a)
		a = XInternAtom(dpy, "_NET_WM_WINDOW_OPACITY", False);
	if (v >= 1000) {
		XDeleteProperty(dpy, xwin, a);
	} else {
		unsigned long c = (unsigned long)(CLAMP(o, 0, 1) * 4294967295.0);
		XChangeProperty(dpy, xwin, a, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&c, 1);
	}
}

/* An OpenGL window over everything: no frame, the screen's own depth (opaque). */
static gboolean gl_open(gboolean software_ok, gboolean still)
{
	dpy = XOpenDisplay(NULL);
	if (!dpy)
		return FALSE;
	int scr = DefaultScreen(dpy);
	char cm[32];
	snprintf(cm, sizeof cm, "_NET_WM_CM_S%d", scr);
	composited = !still && XGetSelectionOwner(dpy, XInternAtom(dpy, cm, False)) != None;
	int attrs[] = {GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_DOUBLEBUFFER, True,
		       GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8, None};
	int n = 0;
	GLXFBConfig *cfg = glXChooseFBConfig(dpy, scr, attrs, &n), chosen = NULL;
	XVisualInfo *vi = NULL;
	for (int i = 0; i < n && !chosen; i++) {
		XVisualInfo *v = glXGetVisualFromFBConfig(dpy, cfg[i]);
		if (v && v->depth == DefaultDepth(dpy, scr)) { chosen = cfg[i]; vi = v; }
		else if (v) XFree(v);
	}
	if (cfg)
		XFree(cfg);
	if (!chosen)
		return FALSE;
	ctx = glXCreateNewContext(dpy, chosen, GLX_RGBA_TYPE, NULL, True);
	if (!ctx)
		return FALSE;
	XSetWindowAttributes wa = {0};
	wa.override_redirect = True;
	wa.background_pixmap = None;
	wa.colormap = XCreateColormap(dpy, RootWindow(dpy, scr), vi->visual, AllocNone);
	wa.event_mask = KeyPressMask | ButtonPressMask | ButtonReleaseMask | StructureNotifyMask | ExposureMask;
	xwin = XCreateWindow(dpy, RootWindow(dpy, scr), 0, 0, SW, SH, 0, vi->depth, InputOutput, vi->visual,
			     CWOverrideRedirect | CWBackPixmap | CWColormap | CWEventMask, &wa);
	XFree(vi);
	XClassHint ch = {"g4-welcome", "G4-welcome"};
	XSetClassHint(dpy, xwin, &ch);
	XStoreName(dpy, xwin, "Welcome to G4 Linux");
	if (!glXMakeCurrent(dpy, xwin, ctx))
		return FALSE;
	const char *r = (const char *)glGetString(GL_RENDERER);
	const char *ext = (const char *)glGetString(GL_EXTENSIONS);
	if (g_getenv("G4_WELCOME_DEBUG"))
		g_printerr("g4-welcome: %s, OpenGL %s\n", r ? r : "?", (const char *)glGetString(GL_VERSION));
	gboolean soft_gl = r && (strstr(r, "llvmpipe") || strstr(r, "softpipe") || strstr(r, "Software") || strstr(r, "swrast"));
	if (!r || !ext || (!strstr(ext, "GL_ARB_texture_rectangle") && !strstr(ext, "GL_NV_texture_rectangle")) ||
	    (soft_gl && !software_ok) || !glXIsDirect(dpy, ctx)) {
		glXMakeCurrent(dpy, None, NULL);
		glXDestroyContext(dpy, ctx);
		XDestroyWindow(dpy, xwin);
		XCloseDisplay(dpy);
		dpy = NULL;
		return FALSE;
	}
	/* Everything onto the chip now, before it's seen: one picture at the screen's size
	 * (two with no compositor, the desktop's), the rest small. */
	t_back = upload(backdrop, TRUE);
	if (!composited)
		t_desk = upload(desk, TRUE);
	double U = 8.5 * SH / 768;              /* (the G4 at its largest, 180 pixels on the 12-inch, a little over) */
	cairo_surface_t *m = g4_mark(U, FALSE), *ms = g4_mark(U, TRUE), *mso = soft(ms, 5);
	t_mark = upload(m, TRUE);
	t_mark_shape = upload(ms, TRUE);
	t_mark_soft = upload(mso, TRUE);
	cairo_surface_t *msh = shadow_of(mso);
	t_mark_shadow = upload(msh, TRUE);
	cairo_surface_destroy(msh);
	cairo_surface_destroy(m);
	cairo_surface_destroy(ms);
	cairo_surface_destroy(mso);
	for (int i = 0; i < N_TEXTS; i++) {
		t_text[i] = upload(text_pic[i], TRUE);
		t_text_soft[i] = upload(text_soft[i], TRUE);
		t_text_shadow[i] = upload(text_shadow[i], TRUE);
	}
	make_lights();
	make_motes();
	/* Thirty frames a second, every other refresh. */
	PFNGLXSWAPINTERVALMESAPROC iv = (PFNGLXSWAPINTERVALMESAPROC)glXGetProcAddress((const GLubyte *)"glXSwapIntervalMESA");
	if (iv)
		iv(2);
	glViewport(0, 0, SW, SH);
	for (double t = 0; t < PLAN_END; t += 4)        /* (warmed up: every texture drawn once) */
		gl_frame(t);
	glFinish();
	if (!still) {
		if (composited)
			set_opacity(0);         /* (and faded in by the compositor, out of the desktop) */
		gl_frame(0);
		glXSwapBuffers(dpy, xwin);
		glFinish();
		XMapRaised(dpy, xwin);
		XEvent e;
		do XNextEvent(dpy, &e); while (e.type != MapNotify);
	}
	return TRUE;
}

/* Kept on top: anything else mapping over it is put back under (but never the lock
 * screen: it comes first, always). */
static void keep_on_top(Window w)
{
	if (w < 0x40000)                        /* (X's own: its screen saver, the compositor's overlay) */
		return;
	XClassHint h = {0};
	gboolean lock = FALSE;
	if (XGetClassHint(dpy, w, &h)) {
		lock = h.res_name && strstr(h.res_name, "g4-lock");
		if (h.res_name) XFree(h.res_name);
		if (h.res_class) XFree(h.res_class);
	}
	char *name = NULL;
	if (!lock && XFetchName(dpy, w, &name) && name)
		lock = g_str_has_prefix(name, "Lock Screen");
	if (name)
		XFree(name);
	/* (At most twenty times a second: never a raising match with another program.) */
	static double since;
	static int n;
	if (now_s() - since > 1) {
		since = now_s();
		n = 0;
	}
	if (!lock && n++ < 20)
		XRaiseWindow(dpy, xwin);
}

static void hide_pointer(void)
{
	static char none[8];
	Pixmap p = XCreateBitmapFromData(dpy, xwin, none, 8, 8);
	XColor c = {0};
	Cursor cur = XCreatePixmapCursor(dpy, p, p, &c, &c, 0, 0);
	XDefineCursor(dpy, xwin, cur);
	XFreePixmap(dpy, p);
}

static double shot_at = -1;     /* (tests: G4_WELCOME_SHOT) */
static const char *shot_name;

/* The film, start to end; FALSE if it was ended early (Escape, on a replay). */
static gboolean gl_play(void)
{
	XSelectInput(dpy, DefaultRootWindow(dpy), SubstructureNotifyMask);
	hide_pointer();
	/* Every key and click comes here, and does nothing (the first time), or Escape ends
	 * it (a replay). (Tried for a second: something else may have them a moment.) */
	gboolean keys = FALSE, pointer = FALSE;
	for (int i = 0; i < 40 && !(keys && pointer); i++) {
		keys = keys || XGrabKeyboard(dpy, xwin, False, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess;
		pointer = pointer || XGrabPointer(dpy, xwin, False, ButtonPressMask | ButtonReleaseMask, GrabModeAsync,
						  GrabModeAsync, None, None, CurrentTime) == GrabSuccess;
		if (!(keys && pointer))
			g_usleep(25000);
	}
	music_start();
	double start = now_s(), last = start, prev = 0, prev_t = 0, worst = 0;
	int frames = 0, late = 0;
	GString *lates = g_string_new(NULL);    /* (G4_WELCOME_DEBUG: when each late one was) */
	for (;;) {
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			if (e.type == KeyPress && replay && XLookupKeysym(&e.xkey, 0) == XK_Escape && quit_at < 0) {
				quit_at = now_s();
				g_atomic_int_set(&M.stop, 1);
			} else if (e.type == MapNotify && e.xmap.window != xwin && e.xmap.event == DefaultRootWindow(dpy)) {
				keep_on_top(e.xmap.window);
			} else if (e.type == ConfigureNotify && e.xconfigure.window != xwin && e.xconfigure.event == DefaultRootWindow(dpy) &&
				   e.xconfigure.above == xwin) {
				keep_on_top(e.xconfigure.window);   /* (raised over it) */
			}
		}
		double now = now_s(), t = film_clock();
		if (t >= PLAN_END || (quit_at >= 0 && now - quit_at >= 0.6))
			break;
		if (frames) {
			if (now - prev > 1.5 / 30) {
				late++;
				g_string_append_printf(lates, " %.2f-%.2f s (%.0f ms)", prev_t, t, (now - prev) * 1000);
			}
			worst = MAX(worst, now - prev);
		}
		prev = now;
		prev_t = t;
		/* With a compositor the film fades as a window, out of the desktop and back into
		 * it. While it fades in, nothing in it moves (the frame drawn before it was
		 * shown): the compositor has the chip to itself until it hands the screen over
		 * to the film; and once only the frosted wallpaper is left there's nothing more
		 * to draw, before the compositor takes the screen back for the melt. */
		if (composited)
			set_opacity(1 - desk_at(t));
		if (!composited || (t >= STILL_UNTIL && t < TITLES_OUT + OUT_S + 0.03 && quit_at < 0)) {
			gl_frame(t);
			gboolean shoot = shot_at >= 0 && t >= shot_at;
			if (shoot) {
				g_autofree char *f = g_strdup_printf("%s-gl.png", shot_name);
				gl_save(f);
			}
			glXSwapBuffers(dpy, xwin);
			if (shoot) {
				glFinish();
				g_usleep(70000);        /* (shown) */
				g_autofree char *f = g_strdup_printf("%s-screen.png", shot_name);
				screen_shot(f);
				g_printerr("g4-welcome: pictures at %.2f s: %s-gl.png, %s-screen.png\n", t, shot_name, shot_name);
				shot_at = -1;
			}
		} else {
			XFlush(dpy);
		}
		double done = now_s();
		/* (No refresh waited for: thirty a second by the clock.) */
		if (done - last < 1.0 / 32)
			g_usleep((gulong)((1.0 / 30 - (done - last)) * 1e6));
		last = now_s();
		frames++;
	}
	if (composited) {
		set_opacity(0);
		XSync(dpy, False);
	} else {
		gl_frame(PLAN_END);             /* the desktop, as it was */
		glXSwapBuffers(dpy, xwin);
		glFinish();
	}
	if (g_getenv("G4_WELCOME_DEBUG"))
		g_printerr("g4-welcome: %d frames in %.2f s (film %.2f s), %d late, the longest %.0f ms; %s, %s\n", frames,
			   now_s() - start, film_clock(), late, worst * 1000, M.thread ? "timed by the music" : "timed by the clock",
			   composited ? "with a compositor" : "no compositor");
	if (g_getenv("G4_WELCOME_DEBUG") && lates->len)
		g_printerr("g4-welcome: late between%s\n", lates->str);
	g_string_free(lates, TRUE);
	music_end();
	XUngrabPointer(dpy, CurrentTime);
	XUngrabKeyboard(dpy, CurrentTime);
	glXMakeCurrent(dpy, None, NULL);
	glXDestroyContext(dpy, ctx);
	XDestroyWindow(dpy, xwin);
	XCloseDisplay(dpy);
	return quit_at < 0;
}

/* (Tests: the screen as it is, through X, as a picture.) */
static void screen_shot(const char *out)
{
	XImage *im = XGetImage(dpy, DefaultRootWindow(dpy), 0, 0, SW, SH, AllPlanes, ZPixmap);
	if (!im)
		return;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, SH);
	cairo_surface_flush(s);
	unsigned char *d = cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s);
	for (int y = 0; y < SH; y++)
		for (int x = 0; x < SW; x++) {
			unsigned long v = XGetPixel(im, x, y);
			int r = (int)((v & im->red_mask) >> __builtin_ctzl(im->red_mask)), g = (int)((v & im->green_mask) >> __builtin_ctzl(im->green_mask)),
			    b = (int)((v & im->blue_mask) >> __builtin_ctzl(im->blue_mask));
			((uint32_t *)(d + y * stride))[x] = (uint32_t)r << 16 | g << 8 | b;
		}
	cairo_surface_mark_dirty(s);
	cairo_surface_write_to_png(s, out);
	cairo_surface_destroy(s);
	XDestroyImage(im);
}

static gboolean gl_save(const char *out);
static gboolean gl_still(double t, const char *out)
{
	gl_frame(t);
	return gl_save(out);
}

/* What OpenGL has drawn (its back buffer), as a picture. */
static gboolean gl_save(const char *out)
{
	glFinish();
	unsigned char *px = g_malloc((size_t)SW * SH * 4);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glReadBuffer(GL_BACK);
	glReadPixels(0, 0, SW, SH, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, px);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, SH);
	cairo_surface_flush(s);
	unsigned char *d = cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s);
	for (int y = 0; y < SH; y++)
		memcpy(d + y * stride, px + (size_t)(SH - 1 - y) * SW * 4, (size_t)SW * 4);
	cairo_surface_mark_dirty(s);
	gboolean ok = cairo_surface_write_to_png(s, out) == CAIRO_STATUS_SUCCESS;
	cairo_surface_destroy(s);
	g_free(px);
	return ok;
}

/* ================================================================================== */
/* ---- With cairo: the same film, gentler (no OpenGL worth the name) ---- */

static cairo_surface_t *c_mark, *c_back, *c_desk;     /* (c_back, c_desk: where they're quickest to draw) */
static GtkWidget *cwin;

static void c_words(cairo_t *cr, int i, double cx, double cy, double a, double scale)
{
	if (a <= 0.003)
		return;
	cairo_surface_t *s = text_pic[i];
	double w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	cairo_save(cr);
	cairo_translate(cr, cx, cy);
	cairo_scale(cr, scale, scale);
	cairo_set_source_rgba(cr, 0, 0, 0.03, 0.45 * a);
	cairo_mask_surface(cr, s, -w / 2 + 1, -h / 2 + 3);
	cairo_set_source_rgba(cr, 1, 1, 1, a);
	cairo_mask_surface(cr, s, -w / 2, -h / 2);
	cairo_restore(cr);
}

static void c_frame(cairo_t *cr, double t)
{
	double d = desk_at(t);
	if (d >= 1) {
		cairo_set_source_surface(cr, c_desk, 0, 0);
		cairo_paint(cr);
		return;
	}
	/* The frosted wallpaper (no drift here). */
	cairo_set_source_surface(cr, c_back, 0, 0);
	cairo_paint(cr);
	double k = SH / 768.0;
	for (int i = 0; i < N_WORDS; i++) {
		double t0 = greet_at(i), hold = greet_at(i + 1) - t0;
		/* (One at a time here: the next comes as this one goes.) */
		double a = env(t, t0 + 0.1, 0.35, t0 + hold + 0.25, 0.3), p = (t - t0) / (hold + GREET_PAST);
		c_words(cr, i, SW / 2.0, TEXT_Y - 10 * k * p, a, 0.94 + 0.08 * CLAMP(p, 0, 1));
	}
	c_words(cr, T_KIA, SW / 2.0, TEXT_Y, env(t, KIA_IN, 0.5, KIA_OUT - 0.2, 0.4), 0.96 + 0.04 * ease((t - KIA_IN) / 0.8));
	c_words(cr, T_CROESO, SW / 2.0, TEXT_Y, env(t, CROESO_IN + 0.2, 0.5, CROESO_OUT, 0.4), 0.96 + 0.04 * ease((t - CROESO_IN) / 0.8));
	double out = 1 - ease((t - TITLES_OUT) / OUT_S);
	double a = ease((t - G4_IN) / 1.0) * out;
	if (a > 0 && c_mark) {
		double x, y, z, h, turn;
		g4_place(t, &x, &y, &z, &h, &turn);
		double mw = cairo_image_surface_get_width(c_mark), mh = cairo_image_surface_get_height(c_mark);
		double s = h / (mh * 24.0 / 28);
		cairo_save(cr);
		cairo_translate(cr, x, y);
		cairo_scale(cr, s, s);
		cairo_set_source_surface(cr, c_mark, -mw / 2, -mh / 2);
		cairo_paint_with_alpha(cr, a);
		cairo_restore(cr);
		c_words(cr, T_NAME, SW / 2.0, SH * 0.42 + 132 * k, env(t, G4_NAME, 0.6, G4_BACK + 0.3, 0.5), 1);
	}
	c_words(cr, T_TASMAN, SW / 2.0, SH * 0.48, ease((t - TASMAN_IN) / 1.2) * out, 1);
	c_words(cr, T_MINERALE, SW / 2.0, SH * 0.48 + 84 * k, ease((t - MINERALE_IN) / 1.0) * out, 1);
	if (d > 0.003) {
		cairo_set_source_surface(cr, c_desk, 0, 0);
		cairo_paint_with_alpha(cr, d);
	}
}

static gboolean c_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	c_frame(cr, MIN(film_clock(), PLAN_END));
	return TRUE;
}

static gboolean c_tick(GtkWidget *w, GdkFrameClock *c, gpointer u)
{
	(void)c; (void)u;
	if (film_clock() >= PLAN_END || (quit_at >= 0 && now_s() - quit_at >= 0.6)) {
		gtk_main_quit();
		return G_SOURCE_REMOVE;
	}
	gtk_widget_queue_draw(w);
	return G_SOURCE_CONTINUE;
}

static gboolean c_input(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)u;
	if (replay && e->type == GDK_KEY_PRESS && e->key.keyval == GDK_KEY_Escape && quit_at < 0) {
		quit_at = now_s();
		g_atomic_int_set(&M.stop, 1);
	}
	return TRUE;                            /* (everything else: nothing) */
}

/* Kept on top here too (see keep_on_top). */
static GdkFilterReturn c_root(GdkXEvent *xe, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	XEvent *x = xe;
	if (x->type == MapNotify && cwin && gtk_widget_get_window(cwin) && x->xmap.window >= 0x40000 &&
	    x->xmap.window != GDK_WINDOW_XID(gtk_widget_get_window(cwin))) {
		XClassHint h = {0};
		gboolean lock = FALSE;
		Display *xd = GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
		gdk_x11_display_error_trap_push(gdk_display_get_default());
		if (XGetClassHint(xd, x->xmap.window, &h)) {
			lock = h.res_name && strstr(h.res_name, "g4-lock");
			if (h.res_name) XFree(h.res_name);
			if (h.res_class) XFree(h.res_class);
		}
		gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
		if (!lock)
			gdk_window_raise(gtk_widget_get_window(cwin));
	}
	return GDK_FILTER_CONTINUE;
}

static cairo_surface_t *c_copy(GdkWindow *gw, cairo_surface_t *s)
{
	cairo_surface_t *out = gdk_window_create_similar_surface(gw, CAIRO_CONTENT_COLOR, SW, SH);
	cairo_t *cr = cairo_create(out);
	cairo_set_source_surface(cr, s, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	return out;
}

static gboolean c_play(void)
{
	c_mark = g4_mark(8.5 * SH / 768, FALSE);
	cwin = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_widget_set_app_paintable(cwin, TRUE);
	gtk_window_set_default_size(GTK_WINDOW(cwin), SW, SH);
	gtk_widget_set_size_request(cwin, SW, SH);
	gtk_widget_add_events(cwin, GDK_BUTTON_PRESS_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(cwin, "draw", G_CALLBACK(c_draw), NULL);
	g_signal_connect(cwin, "button-press-event", G_CALLBACK(c_input), NULL);
	g_signal_connect(cwin, "key-press-event", G_CALLBACK(c_input), NULL);
	gtk_window_move(GTK_WINDOW(cwin), 0, 0);
	gtk_widget_realize(cwin);
	GdkWindow *gw = gtk_widget_get_window(cwin);
	c_back = c_copy(gw, backdrop);
	c_desk = c_copy(gw, desk);
	gtk_widget_show(cwin);
	gdk_window_set_cursor(gw, gdk_cursor_new_for_display(gdk_display_get_default(), GDK_BLANK_CURSOR));
	gdk_seat_grab(gdk_display_get_default_seat(gdk_display_get_default()), gw, GDK_SEAT_CAPABILITY_ALL, TRUE, NULL, NULL, NULL, NULL);
	GdkWindow *root = gdk_get_default_root_window();
	gdk_window_set_events(root, gdk_window_get_events(root) | GDK_SUBSTRUCTURE_MASK);
	gdk_window_add_filter(root, c_root, NULL);
	music_start();
	gtk_widget_add_tick_callback(cwin, c_tick, NULL, NULL);
	gtk_main();
	music_end();
	gdk_seat_ungrab(gdk_display_get_default_seat(gdk_display_get_default()));
	gtk_widget_destroy(cwin);
	gdk_display_flush(gdk_display_get_default());
	return quit_at < 0;
}

/* ================================================================================== */

int main(int argc, char **argv)
{
	gdk_set_allowed_backends("x11");
	gtk_init(&argc, &argv);
	double still_t = -1;
	const char *still_out = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--replay"))
			replay = TRUE;
		else if (!strcmp(argv[i], "--still") && i + 2 < argc) {
			still_t = atof(argv[i + 1]);
			still_out = argv[i + 2];
			i += 2;
		}
	}
	GdkWindow *root = gdk_get_default_root_window();
	SW = gdk_window_get_width(root);
	SH = gdk_window_get_height(root);

	make_backgrounds();
	make_texts();
	/* The music made for it is 33 seconds; another is followed all the same, the film
	 * stretched to it (within reason), so that they end together. */
	double music_s = still_out || g_getenv("G4_WELCOME_SILENT") ? 0 : music_load();
	const char *shot = g_getenv("G4_WELCOME_SHOT");
	if (shot && strchr(shot, ':')) {
		shot_at = atof(shot);
		shot_name = strchr(shot, ':') + 1;
	}
	if (music_s > PLAN_END * 0.8 && music_s < PLAN_END * 1.25)
		stretch = music_s / PLAN_END;

	/* OpenGL where the chip is one G4 Linux has proven for it (the GeForce FX), else cairo. */
	const char *want = g_getenv("G4_WELCOME_GL");
	gboolean try_gl = want ? atoi(want) != 0 : g_file_test("/dev/dri/card0", G_FILE_TEST_EXISTS);
	if (try_gl && !want) {
		/* (The Radeons draw 3D through Mesa Amber; not yet proven fast enough for this.) */
		g_autofree char *vendor = NULL;
		g_file_get_contents("/sys/class/drm/card0/device/vendor", &vendor, NULL, NULL);
		try_gl = vendor && g_str_has_prefix(vendor, "0x10de");
	}
	gboolean gl = try_gl && gl_open(want && atoi(want) != 0, still_out != NULL);

	if (still_out) {
		gboolean ok;
		if (gl) {
			ok = gl_still(still_t, still_out);
		} else {
			c_mark = g4_mark(8.5 * SH / 768, FALSE);
			c_back = backdrop;
			c_desk = desk;
			cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SW, SH);
			cairo_t *cr = cairo_create(s);
			c_frame(cr, still_t);
			cairo_destroy(cr);
			ok = cairo_surface_write_to_png(s, still_out) == CAIRO_STATUS_SUCCESS;
			cairo_surface_destroy(s);
		}
		g_printerr("g4-welcome: %s at %.2f s (%s)\n", still_out, still_t, gl ? "OpenGL" : "cairo");
		return ok ? 0 : 1;
	}

	gboolean whole = gl ? gl_play() : c_play();
	/* A first login that played to the end: the Setup Assistant next, if it has
	 * anything to do (it decides, and opens over the desktop the film ended on). */
	if (!replay && whole) {
		const char *next = "/usr/libexec/g4linux/g4-setup-assistant";
		if (g_file_test(next, G_FILE_TEST_IS_EXECUTABLE))
			execl(next, "g4-setup-assistant", "--after-film", (char *)NULL);
	}
	return 0;
}
