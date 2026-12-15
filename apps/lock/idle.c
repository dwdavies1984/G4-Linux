/* idle.c: the Mac left alone.
 *
 * How long since a key or the pointer was last used is the X server's (the
 * MIT-SCREEN-SAVER extension's idle time), so programs that keep the screen awake
 * while they play a film (XResetScreenSaver, `xset s reset`) are heard. Then, as set
 * in ~/.config/g4linux/lock:
 *
 *   the screen saver, if there is one (a slow drift of the wallpaper);
 *   at display-sleep, the screen dims (the graphics chip's gamma, over two seconds),
 *   and 15 seconds later turns off (DPMS);
 *   require-password seconds after the screen saver began or the screen went off,
 *   the screen locks (at once, by default: as it goes off).
 *
 * The X server's own blanking and DPMS timers are switched off: this does it. */
#define _GNU_SOURCE
#include "lock.h"

#include <X11/Xatom.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/dpms.h>
#include <X11/extensions/scrnsaver.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define DIM_SECS 15             /* dim this long before the screen turns off */
#define DIM_FADE 2.0            /* the dimming takes this long */
#define DIM_TO .4               /* how bright, dimmed */
#define NEVER 1e18

static XScreenSaverInfo *info;
static bool have_dpms, have_gamma;
static bool dimmed, asleep;
static double dim_started, undim_at, idle_next, last_idle;
static double saver_retry, lock_retry;

typedef struct {
	RRCrtc crtc;
	XRRCrtcGamma *saved;
} Ramp;
static Ramp ramps[8];
static int nramps;

/* ---- Dimming: the gamma ramps, scaled ---- */

static void gamma_save(void)
{
	nramps = 0;
	XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, lock_root());
	if (!res)
		return;
	for (int i = 0; i < res->ncrtc && nramps < 8; i++) {
		int size = XRRGetCrtcGammaSize(dpy, res->crtcs[i]);
		if (size < 2)
			continue;
		XRRCrtcGamma *g = XRRGetCrtcGamma(dpy, res->crtcs[i]);
		if (!g)
			continue;
		ramps[nramps++] = (Ramp){res->crtcs[i], g};
	}
	XRRFreeScreenResources(res);
}

static void gamma_scale(double k)
{
	for (int i = 0; i < nramps; i++) {
		XRRCrtcGamma *s = ramps[i].saved, *g = XRRAllocGamma(s->size);
		if (!g)
			continue;
		for (int j = 0; j < s->size; j++) {
			g->red[j] = s->red[j] * k;
			g->green[j] = s->green[j] * k;
			g->blue[j] = s->blue[j] * k;
		}
		XRRSetCrtcGamma(dpy, ramps[i].crtc, g);
		XRRFreeGamma(g);
	}
	XFlush(dpy);
}

/* While dimmed, the root window says so: a locker that stops then leaves the next
 * one a note to brighten the screen again. */
static Atom dim_atom(void) { return XInternAtom(dpy, "_G4_LOCK_DIMMED", False); }

static void undim(void)
{
	if (!dimmed)
		return;
	gamma_scale(1);
	for (int i = 0; i < nramps; i++)
		XRRFreeGamma(ramps[i].saved);
	nramps = 0;
	dimmed = false;
	undim_at = 0;
	XDeleteProperty(dpy, lock_root(), dim_atom());
	XFlush(dpy);
}

/* After a locker stopped while dimmed: plain, straight ramps. */
static void gamma_reset(void)
{
	XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, lock_root());
	for (int i = 0; res && i < res->ncrtc; i++) {
		int size = XRRGetCrtcGammaSize(dpy, res->crtcs[i]);
		XRRCrtcGamma *g = size > 1 ? XRRAllocGamma(size) : NULL;
		if (!g)
			continue;
		for (int j = 0; j < size; j++)
			g->red[j] = g->green[j] = g->blue[j] = (unsigned short)((double)j * 65535 / (size - 1) + .5);
		XRRSetCrtcGamma(dpy, res->crtcs[i], g);
		XRRFreeGamma(g);
	}
	if (res)
		XRRFreeScreenResources(res);
	XDeleteProperty(dpy, lock_root(), dim_atom());
}

static void dim_begin(double t)
{
	if (dimmed || !have_gamma)
		return;
	gamma_save();
	if (!nramps)
		return;
	dimmed = true;
	dim_started = t;
	long one = 1;
	XChangeProperty(dpy, lock_root(), dim_atom(), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&one, 1);
}

void display_off(void)
{
	if (have_dpms) {
		DPMSForceLevel(dpy, DPMSModeOff);
		XFlush(dpy);
	}
}

/* ---- Watching ---- */

void idle_init(void)
{
	int ev, err, major, minor;
	if (XScreenSaverQueryExtension(dpy, &ev, &err))
		info = XScreenSaverAllocInfo();
	if (!info)
		say("the X server has no MIT-SCREEN-SAVER extension: no screen saver or locking by itself");
	/* Ours, not the X server's: its blanking and DPMS timers off, DPMS itself on. */
	XSetScreenSaver(dpy, 0, 0, DontPreferBlanking, AllowExposures);
	if (DPMSQueryExtension(dpy, &ev, &err) && DPMSCapable(dpy)) {
		have_dpms = true;
		DPMSSetTimeouts(dpy, 0, 0, 0);
		DPMSEnable(dpy);
	}
	have_gamma = XRRQueryExtension(dpy, &ev, &err) && XRRQueryVersion(dpy, &major, &minor) &&
		     (major > 1 || (major == 1 && minor >= 2));
	if (have_gamma) {
		Atom type;
		int format;
		unsigned long n = 0, left;
		unsigned char *v = NULL;
		if (XGetWindowProperty(dpy, lock_root(), dim_atom(), 0, 1, False, AnyPropertyType, &type, &format, &n, &left, &v) == Success && v && n) {
			say("the last locker stopped with the screen dimmed: brightening it");
			gamma_reset();
		}
		if (v)
			XFree(v);
	}
	XFlush(dpy);
}

void idle_activity(void)
{
	undim();
	asleep = false;
	saver_retry = lock_retry = 0;
	idle_next = 0;
}

void idle_finish(void)
{
	undim();
}

static void at(double *next, double t)
{
	if (t < *next)
		*next = t;
}

void idle_timers(double t, double *next)
{
	if (undim_at && t >= undim_at)
		undim();
	if (undim_at)
		at(next, undim_at);
	if (dimmed && !undim_at && t - dim_started < DIM_FADE + .2) {
		double k = 1 - (1 - DIM_TO) * fmin(1, (t - dim_started) / DIM_FADE);
		gamma_scale(k);
	}
	if (t < idle_next && !dimmed) {
		at(next, idle_next);
		return;
	}
	settings_changed();
	if (!info) {
		idle_next = t + 60;
		at(next, idle_next);
		return;
	}
	XScreenSaverQueryInfo(dpy, lock_root(), info);
	double idle = info->idle / 1000.0;
	if (idle + .3 < last_idle) {
		/* Someone is back. */
		if (dimmed || asleep)
			idle_activity();
		if (shown && !locked)
			saver_hide();
	}
	last_idle = idle;

	const Settings *s = &settings;
	double saver_at = s->screen_saver > 0 && (s->display_sleep <= 0 || s->screen_saver < s->display_sleep) ? s->screen_saver : NEVER;
	double dim_at = s->display_sleep > 0 ? s->display_sleep : NEVER;
	double sleep_at = s->display_sleep > 0 ? s->display_sleep + DIM_SECS : NEVER;
	double begins = fmin(saver_at, sleep_at);
	double lock_at = s->require_password >= 0 && begins < NEVER ? begins + s->require_password : NEVER;

	if (idle >= saver_at && !shown && t >= saver_retry && idle < sleep_at) {
		if (!saver_show())
			saver_retry = t + 10;
	}
	if (idle >= lock_at && !locked && t >= lock_retry) {
		if (shown)
			saver_to_locked();
		else if (!lock_now(false))
			lock_retry = t + 10;
	}
	if (idle >= dim_at && idle < sleep_at && !dimmed && !asleep && !(locked && shown))
		dim_begin(t);
	if (idle >= sleep_at && !asleep) {
		display_off();
		asleep = true;
		if (dimmed)             /* bright again once the screen is off, for when it wakes */
			undim_at = t + 1;
	}

	/* When to look again: the next of those still to come, and every 5 seconds at
	 * most, so changed settings count soon. */
	double wait = 5;
	double marks[] = {saver_at, lock_at, dim_at, sleep_at};
	for (unsigned i = 0; i < sizeof marks / sizeof *marks; i++)
		if (marks[i] < NEVER && marks[i] > idle)
			wait = fmin(wait, marks[i] - idle);
	if (dimmed)
		wait = fmin(wait, .1);  /* back during the dim: brighten at once */
	else if (asleep && !shown)
		wait = fmin(wait, 1);
	idle_next = t + fmax(wait, .05);
	at(next, idle_next);
}
