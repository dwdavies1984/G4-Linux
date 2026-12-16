/* Full screen, as Catalina has it: the window has the whole screen, the menu bar and the
 * Dock out of the way; the pointer at the top edge of the screen brings the menu bar over
 * it, at the bottom edge the Dock, and they go again once the pointer has left them (not
 * while one of their menus is open, nor while a button is held).
 *
 * The edges are two invisible windows, a pixel high, across the full-screen window's
 * screen and above it, there only while a full-screen window is in front. Brought over it,
 * the panels are in a layer of their own above full screen (stack.c's L_REVEAL). */
#include "wm.h"

#include <time.h>

#define REVEAL_CHECK_MS 120     /* how often, while shown, it looks whether the pointer has left */

static Window edge[2];          /* 0: the top edge, 1: the bottom */
static bool shown[2];           /* the menu bar (0) or the Dock (1) brought over full screen */
static Rect on;                 /* the screen the full-screen window is on */
static double next_check;

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* Which edge a panel belongs to: the strut it reserves, else the half of the screen it's in. */
static int side_of(Client *c)
{
	if (c->strut[2] > 0)
		return 0;
	if (c->strut[3] > 0)
		return 1;
	Rect f = frame_rect(c);
	return f.y + f.h / 2 < sh / 2 ? 0 : 1;
}

bool reveal_over_fullscreen(Client *c)
{
	return c->type == T_DOCK && shown[side_of(c)];
}

static Client *fullscreen_in_front(void)
{
	if (!active || !active->visible)
		return NULL;
	return layer_of(active) == L_FULLSCREEN ? active : NULL;
}

static void hide(int i)
{
	if (shown[i]) {
		shown[i] = false;
		dirty_stack = true;
		debug("the %s back under the full-screen window", i ? "Dock" : "menu bar");
	}
}

/* After each restack: the edges there (and on top) while a full-screen window is in front. */
void reveal_update(void)
{
	Client *f = fullscreen_in_front();
	if (!f) {
		for (int i = 0; i < 2; i++) {
			if (edge[i])
				XUnmapWindow(dpy, edge[i]);
			hide(i);
		}
		return;
	}
	on = monitor_of(f);
	for (int i = 0; i < 2; i++) {
		if (!edge[i]) {
			XSetWindowAttributes a = {.override_redirect = True, .event_mask = EnterWindowMask};
			edge[i] = XCreateWindow(dpy, root, 0, 0, 1, 1, 0, 0, InputOnly, CopyFromParent,
						CWOverrideRedirect | CWEventMask, &a);
		}
		XMoveResizeWindow(dpy, edge[i], on.x, i ? on.y + on.h - 1 : on.y, on.w, 1);
		/* (Out of the way while its panel is shown: a click at the very top of the
		 * screen is the menu bar's.) */
		if (shown[i])
			XUnmapWindow(dpy, edge[i]);
		else
			XMapRaised(dpy, edge[i]);
	}
}

static bool inside(Rect r, int x, int y, int margin)
{
	return x >= r.x - margin && x < r.x + r.w + margin && y >= r.y - margin && y < r.y + r.h + margin;
}

/* Is one of the panel's menus open: a window of its own (override-redirect) showing just
 * below the menu bar, or just above the Dock? */
static bool menu_open(int i, Rect panel)
{
	Window r, p, *kids = NULL;
	unsigned n = 0;
	bool open = false;
	if (!XQueryTree(dpy, root, &r, &p, &kids, &n))
		return false;
	for (unsigned k = 0; k < n && !open; k++) {
		if (kids[k] == edge[0] || kids[k] == edge[1] || find_client(kids[k]))
			continue;
		XWindowAttributes a;
		if (!XGetWindowAttributes(dpy, kids[k], &a) || !a.override_redirect || a.map_state != IsViewable ||
		    a.class == InputOnly || a.width < 8 || a.height < 8)
			continue;
		if (i == 0)
			open = a.y >= panel.y && a.y <= panel.y + panel.h + 8;
		else
			open = a.y + a.height >= panel.y - 8 && a.y + a.height <= panel.y + panel.h;
	}
	if (kids)
		XFree(kids);
	return open;
}

/* The pointer reached an edge: that panel over the full-screen window. */
bool reveal_enter(XCrossingEvent *e)
{
	for (int i = 0; i < 2; i++)
		if (edge[i] && e->window == edge[i]) {
			if (!shown[i] && fullscreen_in_front()) {
				shown[i] = true;
				next_check = now_ms() + REVEAL_CHECK_MS;
				dirty_stack = true;
				debug("the %s over the full-screen window", i ? "Dock" : "menu bar");
			}
			return true;
		}
	return false;
}

long reveal_wait_ms(void)
{
	if (!shown[0] && !shown[1])
		return -1;
	double left = next_check - now_ms();
	return left < 0 ? 0 : (long)left + 1;
}

/* Now and then while shown: gone once the pointer has left it. */
void reveal_timer(void)
{
	if ((!shown[0] && !shown[1]) || now_ms() < next_check)
		return;
	next_check = now_ms() + REVEAL_CHECK_MS;
	if (!fullscreen_in_front()) {
		hide(0);
		hide(1);
		return;
	}
	Window rw, cw;
	int px, py, wx, wy;
	unsigned mask = 0;
	if (!XQueryPointer(dpy, root, &rw, &cw, &px, &py, &wx, &wy, &mask))
		return;
	for (int i = 0; i < 2; i++) {
		if (!shown[i])
			continue;
		bool keep = mask & (Button1Mask | Button2Mask | Button3Mask);
		for (Client *c = clients; c && !keep; c = c->next)
			if (c->type == T_DOCK && c->visible && side_of(c) == i) {
				Rect f = frame_rect(c);
				keep = inside(f, px, py, 2) || menu_open(i, f);
			}
		if (!keep)
			hide(i);
	}
}
