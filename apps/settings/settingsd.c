/* g4-settingsd: System Settings' choices that X forgets at logout, applied at each
 * login and kept applied while the session lasts (g4-session starts it):
 *
 *   - the keyboard's layout and key repeat, and the trackpad's and mouse's settings,
 *     again for each keyboard or pointer plugged in later (X gives a new one X's own);
 *   - the screens as they were last arranged for the screens connected; a screen
 *     plugged in that has no arrangement yet goes to the right of the others, and one
 *     unplugged is turned off, with the desktop made the size of those left;
 *   - the night tint, on and off at the hours chosen;
 *   - the alert bell's volume; and the sound output, back to the Mac's own while the
 *     card chosen is unplugged.
 *
 * Xlib and GLib only, and asleep in poll() between changes.
 *
 *   g4-settingsd          apply, then keep watching (the session's)
 *   g4-settingsd --once   apply and exit (g4-settings --apply)
 */
#define _GNU_SOURCE
#include "apply.h"

#include <X11/extensions/XInput2.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <time.h>
#include <unistd.h>

static Display *dpy;
static char *last_screens;          /* the connected outputs we last arranged for */
static int tint_applied = -1;       /* the night tint we last set: 0 off, 1 on */
static int tint_warmth = -1;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("g4-settingsd: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

static double now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

/* ---- The keyboard and pointers ---- */

static void apply_input(gboolean layout_too)
{
	InputPrefs p;
	input_prefs_load(&p);
	if ((p.set & PREF_LAYOUT) && layout_too) {
		/* Only if it isn't so already: making a keymap costs the X server a moment. */
		const KeyLayout *k = key_layout_named(p.layout);
		g_autofree char *now = current_xkb_layout(dpy);
		g_autofree char *want = k->xkb_variant ? g_strdup_printf("%s(%s)", k->xkb_layout, k->xkb_variant) : g_strdup(k->xkb_layout);
		if (g_strcmp0(now, want) && !apply_keyboard_layout(dpy, p.layout))
			say("couldn't set the keyboard layout %s", p.layout);
	}
	if (p.set & PREF_REPEAT)
		apply_keyboard_repeat(dpy, &p);
	PointerReport r;
	apply_pointers(dpy, &p, &r);
	XFlush(dpy);
}

/* ---- Screens ---- */

static gboolean same_layout(const ScreenLayout *a, const ScreenLayout *b)
{
	if (a->n != b->n)
		return FALSE;
	for (int i = 0; i < a->n; i++) {
		const ScreenPlace *s = &a->s[i], *t = NULL;
		for (int k = 0; k < b->n && !t; k++)
			if (!strcmp(b->s[k].name, s->name))
				t = &b->s[k];
		if (!t || s->on != t->on || (s->on && (s->w != t->w || s->h != t->h || s->x != t->x || s->y != t->y ||
						       (s->rate > 0 && t->rate > 0 && (s->rate - t->rate > .05 || t->rate - s->rate > .05)))))
			return FALSE;
	}
	return TRUE;
}

static void apply_tint(gboolean force);

static void screens_changed(gboolean at_login)
{
	/* Asking each connector (a probe), not X's last answer: a VGA port with no hot-plug
	 * detection (as on some G4s) only says a screen came or went when asked. Only at
	 * login and after RandR says something changed, so it costs nothing at rest. */
	XRRScreenResources *res = XRRGetScreenResources(dpy, DefaultRootWindow(dpy));
	if (!res)
		return;
	g_autofree char *key = connected_key(dpy, res);
	if (!at_login && !g_strcmp0(key, last_screens)) {
		/* Not a screen plugged in or out: our own change, or System Settings'. */
		XRRFreeScreenResources(res);
		apply_tint(TRUE);
		return;
	}
	ScreenLayout want, now;
	layout_current(dpy, res, &now);
	gboolean have = layout_saved(dpy, res, &want);
	if (!have && !at_login) {
		/* A screen with no arrangement yet: on, at its best size, right of the others;
		 * and none left on that has gone (layout_apply turns off what isn't listed). */
		want = now;
		int right = 0;
		for (int i = 0; i < want.n; i++)
			if (want.s[i].on)
				right = MAX(right, want.s[i].x + want.s[i].w);
		for (int i = 0; i < want.n; i++) {
			ScreenPlace *s = &want.s[i];
			if (s->on)
				continue;
			for (int k = 0; k < res->noutput; k++) {
				XRROutputInfo *o = XRRGetOutputInfo(dpy, res, res->outputs[k]);
				if (o && !strcmp(o->name, s->name) && o->nmode) {
					const XRRModeInfo *m = mode_info(res, o->modes[0]);   /* the preferred is first */
					if (m) {
						s->on = TRUE;
						s->w = (int)m->width;
						s->h = (int)m->height;
						s->rate = mode_rate(m);
						s->x = right;
						s->y = 0;
						right += s->w;
					}
				}
				if (o)
					XRRFreeOutputInfo(o);
			}
		}
		have = TRUE;
	}
	XRRFreeScreenResources(res);
	if (have && !same_layout(&want, &now)) {
		g_autofree char *error = NULL;
		if (!layout_apply(dpy, &want, &error))
			say("screens %s: %s", key, error ? error : "not arranged");
		else
			say("screens %s arranged", key);
	}
	g_free(last_screens);
	last_screens = g_steal_pointer(&key);
	apply_tint(TRUE);
}

/* ---- The night tint ---- */

static void apply_tint(gboolean force)
{
	NightTint t;
	night_tint_load(&t);
	int on = night_tint_wanted(&t);
	if (!force && on == tint_applied && (!on || t.warmth == tint_warmth))
		return;
	/* (Nothing to undo if it was never on: leave the screens' ramps alone.) */
	if (on || tint_applied == 1 || (force && tint_applied >= 0))
		apply_night_tint(dpy, on, t.warmth);
	tint_applied = on;
	tint_warmth = t.warmth;
	XFlush(dpy);
}

/* ---- Sound ---- */

static void apply_sound(void)
{
	int v = alert_volume_load();
	if (v >= 0)
		apply_bell(dpy, v);
	sound_output_follow();
	XFlush(dpy);
}

/* ---- Watching ---- */

static volatile sig_atomic_t stop;
static void on_term(int sig) { (void)sig; stop = 1; }

int main(int argc, char **argv)
{
	gboolean once = argc > 1 && !strcmp(argv[1], "--once");
	if (argc > 1 && !once) {
		fprintf(stderr, "usage: g4-settingsd [--once]\n");
		return 2;
	}
	dpy = XOpenDisplay(NULL);
	if (!dpy) {
		say("can't open the display");
		return 1;
	}
	Window root = DefaultRootWindow(dpy);
	apply_input(TRUE);
	apply_sound();
	int rr_event = 0, rr_error = 0;
	gboolean rr = XRRQueryExtension(dpy, &rr_event, &rr_error);
	if (rr)
		screens_changed(TRUE);
	else
		apply_tint(FALSE);
	XSync(dpy, False);
	if (once)
		return 0;

	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);
	signal(SIGHUP, on_term);
	/* Keyboards and pointers coming and going (XInput 2), and screens (RandR). */
	int xi_opcode = 0, ev, err, major = 2, minor = 4;
	if (XQueryExtension(dpy, "XInputExtension", &xi_opcode, &ev, &err) && XIQueryVersion(dpy, &major, &minor) == Success) {
		unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {0};
		XISetMask(bits, XI_HierarchyChanged);
		XIEventMask m = {.deviceid = XIAllDevices, .mask_len = sizeof bits, .mask = bits};
		XISelectEvents(dpy, root, &m, 1);
	}
	if (rr)
		XRRSelectInput(dpy, root, RRScreenChangeNotifyMask | RROutputChangeNotifyMask);
	/* The settings files (System Settings, or a person's editor), and the sound cards. */
	int ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	g_autofree char *conf = g4_config_file("");
	g_mkdir_with_parents(conf, 0755);
	if (ino >= 0) {
		inotify_add_watch(ino, conf, IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE);
		g_autofree char *snd = g4_system_path("/dev/snd");
		inotify_add_watch(ino, snd, IN_CREATE | IN_DELETE);
	}
	XSync(dpy, False);

	double input_at = 0, screens_at = 0, sound_at = 0;   /* when to act, after things settle */
	gboolean tint_due = FALSE;
	time_t tint_minute = time(NULL) / 60;
	while (!stop) {
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			if (e.type == GenericEvent && e.xcookie.extension == xi_opcode && XGetEventData(dpy, &e.xcookie)) {
				if (e.xcookie.evtype == XI_HierarchyChanged) {
					XIHierarchyEvent *h = e.xcookie.data;
					if (h->flags & (XISlaveAdded | XIDeviceEnabled | XISlaveAttached))
						input_at = now_ms() + 400;
				}
				XFreeEventData(dpy, &e.xcookie);
			} else if (rr && (e.type == rr_event + RRScreenChangeNotify || e.type == rr_event + RRNotify)) {
				XRRUpdateConfiguration(&e);
				screens_at = now_ms() + 500;
			}
		}
		double t = now_ms();
		if (input_at && t >= input_at) {
			input_at = 0;
			apply_input(TRUE);
		}
		if (screens_at && t >= screens_at) {
			screens_at = 0;
			screens_changed(FALSE);
		}
		if (sound_at && t >= sound_at) {
			sound_at = 0;
			apply_sound();
		}
		/* The night tint: when its settings change, and at each new minute. */
		if (tint_due || time(NULL) / 60 != tint_minute) {
			tint_due = FALSE;
			tint_minute = time(NULL) / 60;
			apply_tint(FALSE);
		}
		XFlush(dpy);

		/* Asleep until X has something, a file changes, something above is due, or the
		 * next minute (the night tint's hours). */
		time_t wall = time(NULL);
		double timeout = (60 - wall % 60) * 1000.0 + 50;
		double due[] = {input_at, screens_at, sound_at};
		for (int i = 0; i < 3; i++)
			if (due[i])
				timeout = MIN(timeout, MAX(due[i] - now_ms(), 0));
		struct pollfd fds[2] = {{.fd = ConnectionNumber(dpy), .events = POLLIN}, {.fd = ino, .events = POLLIN}};
		if (poll(fds, ino >= 0 ? 2 : 1, (int)timeout) < 0 && errno != EINTR)
			break;
		if (ino >= 0 && (fds[1].revents & POLLIN)) {
			char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
			ssize_t n;
			while ((n = read(ino, buf, sizeof buf)) > 0)
				for (char *p = buf; p < buf + n;) {
					struct inotify_event *ie = (struct inotify_event *)p;
					const char *name = ie->len ? ie->name : "";
					if (!strcmp(name, "input"))
						input_at = now_ms() + 100;
					else if (!strcmp(name, "displays"))
						tint_due = TRUE;
					else if (!strcmp(name, "sound") || g_str_has_prefix(name, "control"))
						sound_at = now_ms() + (g_str_has_prefix(name, "control") ? 1500 : 100);
					p += sizeof *ie + ie->len;
				}
		}
		if (fds[0].revents & (POLLHUP | POLLERR))
			break;   /* X has gone: the session is over */
	}
	XCloseDisplay(dpy);
	return 0;
}
