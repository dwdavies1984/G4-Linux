/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Force Quit Applications (Command-Option-Escape), as the Mac's: a small window listing
 * the programs with windows open (as the Dock names them: apps.c), each with its icon;
 * "(not responding)" in red by any that hasn't answered g4-wm's _NET_WM_PING within
 * three seconds (asked again every three while the window is open). Force Quit, after a
 * sheet asks: its processes (_NET_WM_PID, on this machine, the person's own) are sent
 * SIGTERM, and two seconds later, if they're still there, SIGKILL; a window with no
 * such process has its connection ended (XKillClient). The desktop itself (g4-shell,
 * g4-wm, the compositor, the lock, the session) is never listed and never ended.
 *
 * A window whose close button was used, still open five seconds later and not answering
 * the ping sent with the close: Force Quit is offered for it, its sheet saying so.
 *
 * The window is g4-wm's own, framed like any other. Nothing here runs unless the
 * window is open, a close is being watched or a process is being ended: then a timer,
 * for that. */
#include "wm.h"

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <cairo-xlib.h>
#include <glib.h>
#include <pango/pangocairo.h>
#include <X11/keysym.h>

#define W 340
#define H 282
#define LIST_X 20
#define LIST_Y 58
#define LIST_W 300
#define LIST_H 156
#define ROW 22
#define MAX_ROWS 64
#define PING_EVERY 3000
#define KILL_AFTER 2000
#define OFFER_AFTER 5000
#define MAX_KILLS 64
#define MAX_WATCHES 32

typedef struct {
	char *key;
	Client *rep;
	bool hung;
} Row;

static struct {
	Window win;
	Row rows[MAX_ROWS];
	int n, sel, top;
	bool sheet, offer;            /* the sheet showing; saying it's not responding */
	char *sheet_key;
	double next_round;
	Rect btn, sheet_r, sheet_cancel, sheet_ok;
	Time last_click;
	int last_click_row;
	PangoFontDescription *font, *small, *bold;
} fq;

/* Processes being ended: SIGKILL at AT if still there (its start time the same: not
 * another process with its number since); pid 0: the window's connection ended. */
static struct {
	pid_t pid;
	unsigned long long start;
	Window win;
	double at;
} kills[MAX_KILLS];
static int nkills;

/* Closes being watched: at AT, still open and not answering, Force Quit is offered. */
static struct {
	Window win;
	double at;
} watches[MAX_WATCHES];
static int nwatches;

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

bool fq_is_own(Window w)
{
	return w && w == fq.win;
}

/* ---- Pings ---- */

void ping_client(Client *c, Time t)
{
	c->ping_sent = t ? t : server_time();
	c->ping_mono = now_ms();
	send_protocol(c, A(NET_WM_PING), c->ping_sent);
}

/* Asked, and not answered in three seconds. */
static bool not_answering(Client *c, double now)
{
	return c->can_ping && c->ping_sent && c->ping_answer != c->ping_sent && now - c->ping_mono >= PING_EVERY - 50;
}

/* ---- The list ---- */

static void clear_rows(void)
{
	for (int i = 0; i < fq.n; i++)
		free(fq.rows[i].key);
	fq.n = 0;
}

static int by_name(const void *a, const void *b)
{
	const Row *x = a, *y = b;
	return g_utf8_collate(app_name(x->rep), app_name(y->rep));
}

/* What the list says, to tell whether it changed: each program, and whether it's answering. */
static char *summary(void)
{
	GString *g = g_string_new(NULL);
	for (int i = 0; i < fq.n; i++)
		g_string_append_printf(g, "%s%s\n", fq.rows[i].key, fq.rows[i].hung ? " !" : "");
	return g_string_free(g, FALSE);
}

/* The programs, by name; whether each is answering. True if anything changed. */
static bool rebuild(Client *skip)
{
	char *sel = fq.sel >= 0 && fq.sel < fq.n ? strdup(fq.rows[fq.sel].key) : NULL;
	char *before = summary();
	clear_rows();
	double now = now_ms();
	for (Client *c = clients; c; c = c->next) {
		if (c == skip || !app_window(c) || app_protected(c))
			continue;
		const char *k = app_key(c);
		int i;
		for (i = 0; i < fq.n && strcmp(fq.rows[i].key, k); i++) {
		}
		if (i == fq.n) {
			if (fq.n == MAX_ROWS)
				continue;
			fq.rows[i] = (Row){strdup(k), c, false};
			fq.n++;
		}
		if (c->focus_stamp > fq.rows[i].rep->focus_stamp)
			fq.rows[i].rep = c;
		fq.rows[i].hung |= not_answering(c, now);
	}
	qsort(fq.rows, fq.n, sizeof *fq.rows, by_name);
	fq.sel = -1;
	for (int i = 0; sel && i < fq.n; i++)
		if (!strcmp(fq.rows[i].key, sel))
			fq.sel = i;
	if (fq.sel < 0 && fq.n)
		fq.sel = 0;
	free(sel);
	char *after = summary();
	bool changed = strcmp(before, after) != 0;
	g_free(before);
	g_free(after);
	return changed;
}

/* Each program's windows asked whether they're answering (those that answered the last). */
static void ping_round(void)
{
	Time t = server_time();
	for (Client *c = clients; c; c = c->next)
		if (app_window(c) && c->can_ping && !app_protected(c) && (!c->ping_sent || c->ping_answer == c->ping_sent))
			ping_client(c, t);
	fq.next_round = now_ms() + PING_EVERY;
}

/* ---- Drawing ---- */

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
	cairo_close_path(cr);
}

static int text(cairo_t *cr, PangoFontDescription *f, const char *s, bool markup, double x, double y, int width,
		unsigned colour)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	pango_layout_set_font_description(l, f);
	if (width > 0) {
		pango_layout_set_width(l, width * PANGO_SCALE);
		pango_layout_set_wrap(l, PANGO_WRAP_WORD);
	}
	if (markup)
		pango_layout_set_markup(l, s, -1);
	else
		pango_layout_set_text(l, s, -1);
	int tw, th;
	pango_layout_get_pixel_size(l, &tw, &th);
	rgb(cr, colour);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return th;
}

static void button(cairo_t *cr, Rect r, const char *label, bool blue, bool enabled)
{
	rounded(cr, r.x + 0.5, r.y + 0.5, r.w - 1, r.h - 1, 5);
	if (blue && enabled) {
		/* The accent, a little lighter at the top. */
		unsigned top = shade(look.accent, 1.12), low = look.accent;
		cairo_pattern_t *p = cairo_pattern_create_linear(0, r.y, 0, r.y + r.h);
		cairo_pattern_add_color_stop_rgb(p, 0, ((top >> 16) & 0xff) / 255.0, ((top >> 8) & 0xff) / 255.0,
						  (top & 0xff) / 255.0);
		cairo_pattern_add_color_stop_rgb(p, 1, ((low >> 16) & 0xff) / 255.0, ((low >> 8) & 0xff) / 255.0,
						  (low & 0xff) / 255.0);
		cairo_set_source(cr, p);
		cairo_fill_preserve(cr);
		cairo_pattern_destroy(p);
		rgba(cr, shade(look.accent, 0.55), 0.45);
	} else {
		rgb(cr, look.control);
		cairo_fill_preserve(cr);
		rgb(cr, look.control_edge);
	}
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	PangoLayout *l = pango_cairo_create_layout(cr);
	pango_layout_set_font_description(l, fq.font);
	pango_layout_set_text(l, label, -1);
	int tw, th;
	pango_layout_get_pixel_size(l, &tw, &th);
	if (blue && enabled)
		cairo_set_source_rgb(cr, 1, 1, 1);
	else
		rgb(cr, enabled ? look.text : look.text_disabled);
	cairo_move_to(cr, r.x + (r.w - tw) / 2, r.y + (r.h - th) / 2);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
}

static const char *sheet_name(void)
{
	for (int i = 0; i < fq.n; i++)
		if (fq.sheet_key && !strcmp(fq.rows[i].key, fq.sheet_key))
			return app_name(fq.rows[i].rep);
	return "?";
}

static Client *sheet_client(void)
{
	for (int i = 0; i < fq.n; i++)
		if (fq.sheet_key && !strcmp(fq.rows[i].key, fq.sheet_key))
			return fq.rows[i].rep;
	return NULL;
}

static void publish(void);

static void draw(void)
{
	if (!fq.win)
		return;
	cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
	cairo_t *cr = cairo_create(img);
	rgb(cr, look.window);
	cairo_paint(cr);
	text(cr, fq.font, "If an app doesn’t respond for a while, select its name and click Force Quit.", false,
	     LIST_X, 14, LIST_W, look.text);
	/* The list. */
	cairo_rectangle(cr, LIST_X + 0.5, LIST_Y + 0.5, LIST_W - 1, LIST_H - 1);
	rgb(cr, look.content);
	cairo_fill_preserve(cr);
	rgb(cr, look.list_edge);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	cairo_save(cr);
	cairo_rectangle(cr, LIST_X + 1, LIST_Y + 1, LIST_W - 2, LIST_H - 2);
	cairo_clip(cr);
	int rows = (LIST_H - 2) / ROW;
	for (int i = fq.top; i < fq.n && i < fq.top + rows + 1; i++) {
		int y = LIST_Y + 1 + (i - fq.top) * ROW;
		bool sel = i == fq.sel;
		if (sel) {
			cairo_rectangle(cr, LIST_X + 1, y, LIST_W - 2, ROW);
			rgb(cr, look.accent);
			cairo_fill(cr);
		}
		cairo_set_source_surface(cr, app_icon(fq.rows[i].rep, 16), LIST_X + 8, y + (ROW - 16) / 2);
		cairo_paint(cr);
		char *name = g_markup_escape_text(app_name(fq.rows[i].rep), -1);
		char *m = fq.rows[i].hung ? g_strdup_printf("%s <span foreground=\"%s\">(not responding)</span>", name,
							    sel ? "#ffd2cc" : look.dark ? "#ff453a" : "#d0021b")
					  : g_strdup(name);
		PangoLayout *l = pango_cairo_create_layout(cr);
		pango_layout_set_font_description(l, fq.font);
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
		pango_layout_set_width(l, (LIST_W - 40) * PANGO_SCALE);
		pango_layout_set_markup(l, m, -1);
		int tw, th;
		pango_layout_get_pixel_size(l, &tw, &th);
		rgb(cr, sel ? 0xffffff : look.text);
		cairo_move_to(cr, LIST_X + 32, y + (ROW - th) / 2);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		g_free(m);
		g_free(name);
	}
	cairo_restore(cr);
	/* Below: how to open it, and the button. */
	text(cr, fq.small, "You can open this window by pressing Command-Option-Escape.", false, LIST_X, LIST_Y + LIST_H + 14,
	     196, look.text_secondary);
	fq.btn = (Rect){LIST_X + LIST_W - 96, LIST_Y + LIST_H + 18, 96, 24};
	button(cr, fq.btn, "Force Quit", true, fq.sel >= 0 && !fq.sheet);
	/* The sheet, down from the title bar. */
	if (fq.sheet) {
		cairo_set_source_rgba(cr, 0, 0, 0, look.sheet_dim);
		cairo_paint(cr);
		const char *n = sheet_name();
		char *title = fq.offer ? g_strdup_printf("“%s” isn’t responding.", n)
				       : g_strdup_printf("Do you want to force “%s” to quit?", n);
		const char *more = fq.offer ? "You can wait for it to respond, or force it to quit and lose any unsaved "
					      "changes."
					    : "You will lose any unsaved changes.";
		/* (Measured first, for the sheet's height.) */
		PangoLayout *l = pango_cairo_create_layout(cr);
		pango_layout_set_font_description(l, fq.bold);
		pango_layout_set_width(l, 196 * PANGO_SCALE);
		pango_layout_set_wrap(l, PANGO_WRAP_WORD);
		pango_layout_set_text(l, title, -1);
		int tw, th1, th2;
		pango_layout_get_pixel_size(l, &tw, &th1);
		pango_layout_set_font_description(l, fq.small);
		pango_layout_set_text(l, more, -1);
		pango_layout_get_pixel_size(l, &tw, &th2);
		g_object_unref(l);
		int sh = MAX(16 + 52, 16 + th1 + 6 + th2) + 14 + 24 + 14;
		Rect s = {14, 0, W - 28, sh};
		fq.sheet_r = s;
		for (int k = 1; k <= 6; k++) {
			cairo_rectangle(cr, s.x - k + 3, s.y, s.w + 2 * k - 6, s.h + k);
			cairo_set_source_rgba(cr, 0, 0, 0, 0.035);
			cairo_fill(cr);
		}
		cairo_rectangle(cr, s.x + 0.5, s.y - 0.5, s.w - 1, s.h);
		rgb(cr, look.sheet);
		cairo_fill_preserve(cr);
		rgb(cr, look.sheet_edge);
		cairo_stroke(cr);
		Client *c = sheet_client();
		if (c) {
			cairo_set_source_surface(cr, app_icon(c, 48), s.x + 18, s.y + 16);
			cairo_paint(cr);
		}
		int ty = s.y + 16;
		ty += text(cr, fq.bold, title, false, s.x + 82, ty, 196, look.text) + 6;
		text(cr, fq.small, more, false, s.x + 82, ty, 196, look.text_secondary);
		fq.sheet_ok = (Rect){s.x + s.w - 16 - 96, s.y + s.h - 14 - 24, 96, 24};
		fq.sheet_cancel = (Rect){fq.sheet_ok.x - 10 - 84, fq.sheet_ok.y, 84, 24};
		button(cr, fq.sheet_cancel, fq.offer ? "Wait" : "Cancel", false, true);
		button(cr, fq.sheet_ok, "Force Quit", true, true);
		g_free(title);
	}
	cairo_destroy(cr);
	cairo_surface_t *s = cairo_xlib_surface_create(dpy, fq.win, DefaultVisual(dpy, scr), W, H);
	cr = cairo_create(s);
	cairo_set_source_surface(cr, img, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_flush(s);
	cairo_surface_destroy(s);
	cairo_surface_destroy(img);
	publish();
}

/* For tests: _G4_FORCE_QUIT on it: the sheet (0 none, 1 asking, 2 offering), the row
 * chosen, then each row's window and whether it's answering (1: not responding). */
static void publish(void)
{
	long v[2 + MAX_ROWS * 2];
	int k = 0;
	v[k++] = fq.sheet ? (fq.offer ? 2 : 1) : 0;
	v[k++] = fq.sel;
	for (int i = 0; i < fq.n; i++) {
		v[k++] = (long)fq.rows[i].rep->win;
		v[k++] = fq.rows[i].hung;
	}
	XChangeProperty(dpy, fq.win, A(G4_FORCE_QUIT), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)v, k);
}

static void keep_visible(void)
{
	int rows = (LIST_H - 2) / ROW;
	if (fq.sel < fq.top)
		fq.top = MAX(0, fq.sel);
	if (fq.sel >= fq.top + rows)
		fq.top = fq.sel - rows + 1;
	fq.top = MAX(0, MIN(fq.top, MAX(0, fq.n - rows)));
}

/* ---- Opening and closing ---- */

static void fonts(void)
{
	if (fq.font)
		return;
	fq.font = pango_font_description_from_string("Inter");
	pango_font_description_set_absolute_size(fq.font, 13 * PANGO_SCALE);
	fq.small = pango_font_description_from_string("Inter");
	pango_font_description_set_absolute_size(fq.small, 11 * PANGO_SCALE);
	fq.bold = pango_font_description_from_string("Inter Bold");
	pango_font_description_set_absolute_size(fq.bold, 13 * PANGO_SCALE);
}

void fq_open(Time t)
{
	Client *c = fq.win ? client_of(fq.win) : NULL;
	if (c) {
		activate(c, t, false);
		return;
	}
	fonts();
	apps_refresh();
	XSetWindowAttributes a;
	memset(&a, 0, sizeof a);
	a.background_pixel = screen_pixel(look.window);
	a.event_mask = ExposureMask | ButtonPressMask | KeyPressMask | StructureNotifyMask;
	fq.win = XCreateWindow(dpy, root, 0, 0, W, H, 0, CopyFromParent, InputOutput, CopyFromParent,
			       CWBackPixel | CWEventMask, &a);
	const char *title = "Force Quit Applications";
	XStoreName(dpy, fq.win, title);
	XChangeProperty(dpy, fq.win, A(NET_WM_NAME), A(UTF8_STRING), 8, PropModeReplace, (const unsigned char *)title,
			(int)strlen(title));
	XClassHint ch = {"g4-force-quit", "Force Quit"};
	XSetClassHint(dpy, fq.win, &ch);
	Atom protos[] = {A(WM_DELETE_WINDOW)};
	XSetWMProtocols(dpy, fq.win, protos, 1);
	XWMHints wmh = {.flags = InputHint, .input = True};
	XSetWMHints(dpy, fq.win, &wmh);
	XSizeHints sh = {.flags = PMinSize | PMaxSize, .min_width = W, .min_height = H, .max_width = W, .max_height = H};
	XSetWMNormalHints(dpy, fq.win, &sh);
	long state[2] = {(long)A(NET_WM_STATE_SKIP_TASKBAR), (long)A(NET_WM_STATE_SKIP_PAGER)};
	XChangeProperty(dpy, fq.win, A(NET_WM_STATE), XA_ATOM, 32, PropModeReplace, (unsigned char *)state, 2);
	long pid = getpid();
	XChangeProperty(dpy, fq.win, A(NET_WM_PID), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&pid, 1);
	fq.n = 0;
	fq.sel = -1;
	fq.top = 0;
	fq.sheet = false;
	rebuild(NULL);
	manage(fq.win, false);
	ping_round();
	debug("force quit: open, %d program(s)", fq.n);
	(void)t;
}

static void close_sheet(void)
{
	fq.sheet = false;
	fq.offer = false;
	free(fq.sheet_key);
	fq.sheet_key = NULL;
}

void fq_close(void)
{
	if (!fq.win)
		return;
	close_sheet();
	clear_rows();
	XDestroyWindow(dpy, fq.win);       /* (unmanaged when it's seen to go) */
	fq.win = None;
	debug("force quit: closed");
}

/* ---- Ending a program ---- */

static unsigned long long start_time(pid_t pid)
{
	char path[64], buf[1024];
	snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	char *p = strrchr(buf, ')');
	if (!p)
		return 0;
	/* After the name: state is field 3; the start time field 22. */
	unsigned long long v = 0;
	int field = 2;
	for (char *tok = strtok(p + 1, " "); tok; tok = strtok(NULL, " "))
		if (++field == 22) {
			v = strtoull(tok, NULL, 10);
			break;
		}
	return v;
}

/* Its process, if it's one g4-wm may end: on this machine (WM_CLIENT_MACHINE), the
 * person's own, not the desktop's. */
static pid_t own_process(Client *c)
{
	if (c->pid <= 1 || app_protected(c))
		return 0;
	char host[256] = "";
	gethostname(host, sizeof host - 1);
	XTextProperty tp;
	bool here = false;
	if (XGetWMClientMachine(dpy, c->win, &tp)) {
		here = tp.value && tp.format == 8 && tp.nitems == strlen(host) && !memcmp(tp.value, host, tp.nitems);
		if (tp.value)
			XFree(tp.value);
	}
	if (!here)
		return 0;
	char path[32];
	struct stat st;
	snprintf(path, sizeof path, "/proc/%d", (int)c->pid);
	if (stat(path, &st) || st.st_uid != getuid())
		return 0;
	return c->pid;
}

static void add_kill(pid_t pid, Window win)
{
	if (nkills == MAX_KILLS)
		return;
	kills[nkills].pid = pid;
	kills[nkills].start = pid ? start_time(pid) : 0;
	kills[nkills].win = win;
	/* (A window: a second after its process's SIGKILL, if it's still there.) */
	kills[nkills].at = now_ms() + KILL_AFTER + (pid ? 0 : 1000);
	nkills++;
}

static void force_quit(const char *key)
{
	if (!key)
		return;
	pid_t done[64];
	int nd = 0;
	for (Client *c = clients; c; c = c->next) {
		if (!app_window(c) || strcmp(app_key(c), key) || app_protected(c))
			continue;
		pid_t pid = own_process(c);
		if (!pid) {
			/* (No process of its own to end: its connection, now.) */
			say("force quit: %s (0x%lx): its connection ended", key, c->win);
			XKillClient(dpy, c->win);
			continue;
		}
		bool seen = false;
		for (int i = 0; i < nd; i++)
			seen |= done[i] == pid;
		if (!seen && nd < 64) {
			done[nd++] = pid;
			say("force quit: %s: process %d sent SIGTERM", key, (int)pid);
			add_kill(pid, None);
			kill(pid, SIGTERM);
		}
		add_kill(0, c->win);           /* (if the window outlasts its process: its connection) */
	}
}

/* ---- Events ---- */

static int row_at(int x, int y)
{
	if (x < LIST_X || x >= LIST_X + LIST_W || y < LIST_Y + 1 || y >= LIST_Y + LIST_H - 1)
		return -1;
	int i = fq.top + (y - LIST_Y - 1) / ROW;
	return i < fq.n ? i : -1;
}

static bool inside(Rect r, int x, int y)
{
	return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static void ask(void)
{
	if (fq.sel < 0 || fq.sel >= fq.n)
		return;
	free(fq.sheet_key);
	fq.sheet_key = strdup(fq.rows[fq.sel].key);
	fq.sheet = true;
	fq.offer = false;
	draw();
}

static void answer(bool yes)
{
	char *key = fq.sheet_key ? strdup(fq.sheet_key) : NULL;
	close_sheet();
	if (yes)
		force_quit(key);
	free(key);
	draw();
}

static void press(XButtonEvent *e)
{
	if (fq.sheet) {
		if (e->button != Button1)
			return;
		if (inside(fq.sheet_ok, e->x, e->y))
			answer(true);
		else if (inside(fq.sheet_cancel, e->x, e->y))
			answer(false);
		return;
	}
	if (e->button == Button4 || e->button == Button5) {
		fq.top += e->button == Button4 ? -1 : 1;
		int rows = (LIST_H - 2) / ROW;
		fq.top = MAX(0, MIN(fq.top, MAX(0, fq.n - rows)));
		draw();
		return;
	}
	if (e->button != Button1)
		return;
	int r = row_at(e->x, e->y);
	if (r >= 0) {
		bool twice = r == fq.last_click_row && e->time - fq.last_click < 400;
		fq.sel = r;
		fq.last_click = e->time;
		fq.last_click_row = r;
		draw();
		if (twice)
			ask();
	} else if (inside(fq.btn, e->x, e->y)) {
		ask();
	}
}

static void key(XKeyEvent *e)
{
	KeySym k = XLookupKeysym(e, 0);
	if (fq.sheet) {
		if (k == XK_Return || k == XK_KP_Enter)
			answer(true);
		else if (k == XK_Escape)
			answer(false);
		return;
	}
	switch (k) {
	case XK_Up:
		if (fq.sel > 0)
			fq.sel--;
		keep_visible();
		draw();
		break;
	case XK_Down:
		if (fq.sel < fq.n - 1)
			fq.sel++;
		keep_visible();
		draw();
		break;
	case XK_Return:
	case XK_KP_Enter:
		ask();
		break;
	case XK_Escape:
		fq_close();
		break;
	}
}

/* Its events (true if they were). Keys with Command go on to be shortcuts. */
bool fq_event(XEvent *e)
{
	if (!fq.win || e->xany.window != fq.win)
		return false;
	switch (e->type) {
	case Expose:
		if (e->xexpose.count == 0)
			draw();
		return true;
	case ButtonPress:
		press(&e->xbutton);
		return true;
	case KeyPress:
		/* (Command's keys are shortcuts; the switcher, while it's up, has them all.) */
		if ((e->xkey.state & Mod4Mask) || switcher_on() || dragging())
			return false;
		last_time = last_user_time = e->xkey.time;
		key(&e->xkey);
		return true;
	case ClientMessage:
		if (e->xclient.message_type == A(WM_PROTOCOLS) && (Atom)e->xclient.data.l[0] == A(WM_DELETE_WINDOW)) {
			fq_close();
			return true;
		}
		return false;
	}
	return false;
}

/* ---- Watching a close ---- */

void fq_watch_close(Client *c)
{
	if (!c->can_ping || app_protected(c))
		return;
	for (int i = 0; i < nwatches; i++)
		if (watches[i].win == c->win)
			return;              /* (watched already: from the first close) */
	if (nwatches == MAX_WATCHES)
		return;
	watches[nwatches].win = c->win;
	watches[nwatches].at = now_ms() + OFFER_AFTER;
	nwatches++;
}

/* Force Quit offered for a window that isn't answering. */
static void offer(Client *c)
{
	say("0x%lx (%s) closed five seconds ago and isn't answering: Force Quit offered", c->win,
	    c->res_class ? c->res_class : "?");
	char *k = strdup(app_key(c));
	fq_open(last_time);
	rebuild(NULL);
	for (int i = 0; i < fq.n; i++)
		if (!strcmp(fq.rows[i].key, k))
			fq.sel = i;
	keep_visible();
	free(fq.sheet_key);
	fq.sheet_key = k;
	fq.sheet = true;
	fq.offer = true;
	Client *me = client_of(fq.win);
	if (me)
		activate(me, last_time, false);
	draw();
}

/* ---- Time ---- */

long fq_wait_ms(void)
{
	double soonest = -1;
	if (fq.win)
		soonest = fq.next_round;
	for (int i = 0; i < nkills; i++)
		if (soonest < 0 || kills[i].at < soonest)
			soonest = kills[i].at;
	for (int i = 0; i < nwatches; i++)
		if (soonest < 0 || watches[i].at < soonest)
			soonest = watches[i].at;
	if (soonest < 0)
		return -1;
	double d = soonest - now_ms();
	return d <= 0 ? 0 : (long)d + 1;
}

void fq_timer(void)
{
	double now = now_ms();
	if (fq.win && now >= fq.next_round) {
		if (rebuild(NULL))
			draw();
		ping_round();
	}
	for (int i = 0; i < nkills;) {
		if (kills[i].at > now) {
			i++;
			continue;
		}
		if (kills[i].pid) {
			if (kill(kills[i].pid, 0) == 0 && start_time(kills[i].pid) == kills[i].start) {
				say("force quit: process %d still there: SIGKILL", (int)kills[i].pid);
				kill(kills[i].pid, SIGKILL);
			}
		} else {
			Client *c = client_of(kills[i].win);
			if (c) {
				say("force quit: 0x%lx outlasted its process: its connection ended", c->win);
				XKillClient(dpy, c->win);
			}
		}
		kills[i] = kills[--nkills];
	}
	for (int i = 0; i < nwatches;) {
		if (watches[i].at > now) {
			i++;
			continue;
		}
		Client *c = client_of(watches[i].win);
		watches[i] = watches[--nwatches];
		if (c && c->can_ping && c->ping_sent && c->ping_answer != c->ping_sent)
			offer(c);
	}
}

/* An answer to a ping: is it answering again? */
void fq_ping_answered(Client *c)
{
	for (int i = 0; i < nwatches; i++)
		if (watches[i].win == c->win) {
			watches[i] = watches[--nwatches];
			break;
		}
	if (fq.win && rebuild(NULL))
		draw();
}

/* A window going: out of the list, its close no longer watched, and nothing more to be
 * done to it (its id may be given to another program's window next). */
void fq_forget(Client *c)
{
	for (int i = 0; i < nwatches; i++)
		if (watches[i].win == c->win) {
			watches[i] = watches[--nwatches];
			break;
		}
	for (int i = 0; i < nkills;)
		if (!kills[i].pid && kills[i].win == c->win)
			kills[i] = kills[--nkills];
		else
			i++;
	if (!fq.win || c->win == fq.win)
		return;
	bool had = false;
	for (int i = 0; i < fq.n; i++)
		had |= fq.rows[i].rep == c || !strcmp(fq.rows[i].key, app_key(c));
	if (!had)
		return;
	rebuild(c);
	if (fq.sheet && !sheet_client())
		close_sheet();           /* (it's gone: nothing to ask) */
	draw();
}

/* Light or Dark changed. */
void fq_restyle(void)
{
	if (!fq.win)
		return;
	XSetWindowBackground(dpy, fq.win, screen_pixel(look.window));
	draw();
}

/* A window opening while it's open: in the list. */
void fq_changed(void)
{
	if (fq.win && rebuild(NULL))
		draw();
}
