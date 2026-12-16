/* Snap Assist, as Windows and Split View have it: a window snapped to one half, the other
 * half (if nothing's in it) shows the workspace's other windows as cards, each its
 * program's icon and its title. A click on one (or the arrows and Return) snaps that
 * window into the space left, in front; Escape, a click anywhere else, or anything else
 * at all puts the cards away (a key that isn't for the cards goes on to do what it does),
 * as does the screen locking.
 *
 * The cards are a window of their own over the empty half (see-through with the
 * compositor, plain without), holding the pointer and keyboard while they show. Their
 * places are in _G4_ASSIST on it (CARDINAL[5n]: each card's window, then its x, y, width
 * and height on the screen), for tests and anything else that wants to know. */
#include "wm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cairo-xlib.h>
#include <pango/pangocairo.h>

#define MAX_CARDS 12
#define CARD_W 150
#define CARD_H 112
#define CARD_GAP 16
#define ICON 48

static struct {
	Window win;
	bool shown, argb;
	Visual *visual;
	Colormap cmap;
	int depth;
	Rect r;                       /* where it is (the empty half) */
	Client *snapped;              /* the window just snapped */
	int target;                   /* where a card's window goes */
	Rect mon;
	int n, sel;                   /* the cards, and the one lit */
	Window card_win[MAX_CARDS];   /* (by id: a window may go while they show) */
	Rect card[MAX_CARDS];         /* inside the assist window */
	cairo_surface_t *icon[MAX_CARDS];
	char *title[MAX_CARDS];
} as;

static PangoFontDescription *card_font;

bool assist_shown(void)
{
	return as.shown;
}

static void forget_cards(void)
{
	for (int i = 0; i < as.n; i++) {
		if (as.icon[i])
			cairo_surface_destroy(as.icon[i]);
		free(as.title[i]);
		as.icon[i] = NULL;
		as.title[i] = NULL;
	}
	as.n = 0;
}

void assist_hide(void)
{
	if (!as.shown)
		return;
	as.shown = false;
	XUngrabPointer(dpy, CurrentTime);
	XUngrabKeyboard(dpy, CurrentTime);
	XUnmapWindow(dpy, as.win);
	forget_cards();
	as.snapped = NULL;
	debug("snap assist put away");
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
	cairo_close_path(cr);
}

static void draw(void)
{
	if (!as.shown)
		return;
	cairo_surface_t *s = cairo_xlib_surface_create(dpy, as.win, as.visual, as.r.w, as.r.h);
	cairo_t *cr = cairo_create(s);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	/* The empty half dimmed (with the compositor, the desktop shows through). */
	if (as.argb)
		cairo_set_source_rgba(cr, 0.08, 0.09, 0.12, 0.40);
	else
		cairo_set_source_rgb(cr, 0x3a / 255.0, 0x3e / 255.0, 0x48 / 255.0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	PangoLayout *l = pango_cairo_create_layout(cr);
	pango_layout_set_font_description(l, card_font);
	pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
	pango_layout_set_width(l, (CARD_W - 16) * PANGO_SCALE);
	for (int i = 0; i < as.n; i++) {
		Rect c = as.card[i];
		bool lit = i == as.sel;
		rounded(cr, c.x + 0.5, c.y + 0.5, c.w - 1, c.h - 1, 10);
		if (lit)
			cairo_set_source_rgb(cr, 0xe4 / 255.0, 0xf0 / 255.0, 0xfe / 255.0);
		else
			cairo_set_source_rgb(cr, 0xf5 / 255.0, 0xf5 / 255.0, 0xf7 / 255.0);
		cairo_fill_preserve(cr);
		cairo_set_line_width(cr, lit ? 3 : 1);
		if (lit)
			cairo_set_source_rgb(cr, 0x0a / 255.0, 0x78 / 255.0, 0xf0 / 255.0);   /* G4 Linux's blue */
		else
			cairo_set_source_rgb(cr, 0xc6 / 255.0, 0xc6 / 255.0, 0xcb / 255.0);
		cairo_stroke(cr);
		if (as.icon[i]) {
			cairo_set_source_surface(cr, as.icon[i], c.x + (c.w - ICON) / 2, c.y + 14);
			cairo_paint(cr);
		} else {
			/* No icon given: a plain window. */
			rounded(cr, c.x + (c.w - ICON) / 2 + 4, c.y + 18, ICON - 8, ICON - 12, 4);
			cairo_set_source_rgb(cr, 0xd2 / 255.0, 0xd2 / 255.0, 0xd7 / 255.0);
			cairo_fill(cr);
		}
		pango_layout_set_text(l, as.title[i] ? as.title[i] : "", -1);
		cairo_set_source_rgb(cr, 0x1d / 255.0, 0x1d / 255.0, 0x1f / 255.0);
		cairo_move_to(cr, c.x + 8, c.y + 14 + ICON + 12);
		pango_cairo_show_layout(cr, l);
	}
	g_object_unref(l);
	cairo_destroy(cr);
	cairo_surface_flush(s);
	cairo_surface_destroy(s);
}

static void publish(void)
{
	long v[MAX_CARDS * 5];
	for (int i = 0; i < as.n; i++) {
		v[i * 5] = (long)as.card_win[i];
		v[i * 5 + 1] = as.r.x + as.card[i].x;
		v[i * 5 + 2] = as.r.y + as.card[i].y;
		v[i * 5 + 3] = as.card[i].w;
		v[i * 5 + 4] = as.card[i].h;
	}
	XChangeProperty(dpy, as.win, A(G4_ASSIST), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)v, as.n * 5);
}

static bool candidate(Client *c, Client *snapped)
{
	if (c == snapped || !c->visible || c->minimised || c->snap || c->fullscreen || owner_of(c) || c->skip_taskbar)
		return false;
	if (c->desktop != snapped->desktop && c->desktop != ALL_DESKTOPS)
		return false;
	return focusable(c) && (c->type == T_NORMAL || c->type == T_DIALOG || c->type == T_UTILITY);
}

/* After a window is snapped to a half (target its side): the cards in the other half, if
 * it's empty and there are other windows to offer. */
void assist_offer(Client *snapped, int target, Rect mon)
{
	assist_hide();
	if (target != SNAP_LEFT && target != SNAP_RIGHT)
		return;
	/* The other side's space: from the snapped window's frame to the work area's edge. */
	Rect wa = workarea_of(mon), f = frame_rect(snapped);
	Rect r = target == SNAP_LEFT ? (Rect){f.x + f.w, wa.y, wa.x + wa.w - (f.x + f.w), wa.h}
				     : (Rect){wa.x, wa.y, f.x - wa.x, wa.h};
	if (r.w < CARD_W + 2 * CARD_GAP || r.h < CARD_H + 2 * CARD_GAP)
		return;
	/* Nothing snapped there already. */
	for (Client *c = clients; c; c = c->next)
		if (c != snapped && c->snap && !c->minimised && c->desktop == snapped->desktop) {
			Rect o = frame_rect(c);
			if (o.x < r.x + r.w && r.x < o.x + o.w && o.y < r.y + r.h && r.y < o.y + o.h)
				return;
		}
	/* The windows on offer, the one most recently in front first. */
	Client *offer[MAX_CARDS];
	int n = 0;
	for (Client *c = clients; c; c = c->next) {
		if (!candidate(c, snapped))
			continue;
		if (n < MAX_CARDS) {
			offer[n++] = c;
		} else {
			int least = 0;
			for (int i = 1; i < n; i++)
				if (offer[i]->focus_stamp < offer[least]->focus_stamp)
					least = i;
			if (c->focus_stamp > offer[least]->focus_stamp)
				offer[least] = c;
		}
	}
	if (!n)
		return;
	for (int i = 1; i < n; i++)
		for (int j = i; j > 0 && offer[j]->focus_stamp > offer[j - 1]->focus_stamp; j--) {
			Client *t = offer[j];
			offer[j] = offer[j - 1];
			offer[j - 1] = t;
		}

	bool argb = false;
	{
		char name[32];
		snprintf(name, sizeof name, "_NET_WM_CM_S%d", scr);
		argb = XGetSelectionOwner(dpy, XInternAtom(dpy, name, False)) != None;
	}
	if (!as.win || as.argb != argb) {
		if (as.win)
			XDestroyWindow(dpy, as.win);
		if (as.cmap)
			XFreeColormap(dpy, as.cmap);
		as.cmap = None;
		XSetWindowAttributes a;
		memset(&a, 0, sizeof a);
		a.override_redirect = True;
		a.event_mask = ExposureMask | ButtonPressMask | PointerMotionMask | KeyPressMask;
		unsigned long mask = CWOverrideRedirect | CWEventMask | CWBorderPixel | CWBackPixel;
		XVisualInfo vi;
		if (argb && XMatchVisualInfo(dpy, scr, 32, TrueColor, &vi)) {
			as.visual = vi.visual;
			as.depth = 32;
			as.cmap = XCreateColormap(dpy, root, vi.visual, AllocNone);
			a.colormap = as.cmap;
			mask |= CWColormap;
		} else {
			argb = false;
			as.visual = DefaultVisual(dpy, scr);
			as.depth = DefaultDepth(dpy, scr);
		}
		as.argb = argb;
		as.win = XCreateWindow(dpy, root, r.x, r.y, r.w, r.h, 0, as.depth, InputOutput, as.visual, mask, &a);
		XStoreName(dpy, as.win, "g4-wm snap assist");
		if (!card_font) {
			card_font = pango_font_description_from_string("Inter");
			pango_font_description_set_absolute_size(card_font, 12 * PANGO_SCALE);
		}
	}
	/* The cards in rows, in the middle of the space. */
	int cols = MAX(1, (r.w - CARD_GAP) / (CARD_W + CARD_GAP));
	cols = MIN(cols, n);
	int rows = (n + cols - 1) / cols;
	int gw = cols * CARD_W + (cols - 1) * CARD_GAP, gh = rows * CARD_H + (rows - 1) * CARD_GAP;
	int x0 = (r.w - gw) / 2, y0 = MAX(CARD_GAP, (r.h - gh) / 2);
	as.n = 0;
	for (int i = 0; i < n; i++) {
		int row = i / cols, col = i % cols;
		Rect c = {x0 + col * (CARD_W + CARD_GAP), y0 + row * (CARD_H + CARD_GAP), CARD_W, CARD_H};
		if (c.y + c.h > r.h)
			break;
		as.card[as.n] = c;
		as.card_win[as.n] = offer[i]->win;
		as.icon[as.n] = client_icon(offer[i], ICON);
		as.title[as.n] = strdup(offer[i]->name ? offer[i]->name : "");
		as.n++;
	}
	if (!as.n)
		return;
	as.r = r;
	as.snapped = snapped;
	as.target = target == SNAP_LEFT ? SNAP_RIGHT : SNAP_LEFT;
	as.mon = mon;
	as.sel = 0;
	XMoveResizeWindow(dpy, as.win, r.x, r.y, r.w, r.h);
	XMapRaised(dpy, as.win);
	publish();
	if (XGrabPointer(dpy, as.win, False, ButtonPressMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, None,
			 cur_normal, CurrentTime) != GrabSuccess ||
	    XGrabKeyboard(dpy, as.win, False, GrabModeAsync, GrabModeAsync, CurrentTime) != GrabSuccess) {
		/* (Something else holds the pointer or keyboard: no cards, then.) */
		XUngrabPointer(dpy, CurrentTime);
		XUnmapWindow(dpy, as.win);
		forget_cards();
		return;
	}
	as.shown = true;
	draw();
	debug("snap assist: %d window(s) offered for the %s half", as.n, as.target == SNAP_RIGHT ? "right" : "left");
}

static int card_at(int x, int y)
{
	for (int i = 0; i < as.n; i++) {
		Rect c = as.card[i];
		if (x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h)
			return i;
	}
	return -1;
}

static void pick(int i, Time t)
{
	Client *c = i >= 0 && i < as.n ? client_of(as.card_win[i]) : NULL;
	int target = as.target;
	Rect mon = as.mon;
	assist_hide();
	if (!c || !c->visible)
		return;
	debug("snap assist: 0x%lx to the other half", c->win);
	snap_to_on(c, target, 0, mon);
	activate(c, t, true);
}

/* The events while it shows: true if they were its. */
bool assist_event(XEvent *e)
{
	if (!as.shown)
		return false;
	switch (e->type) {
	case Expose:
		if (e->xexpose.window == as.win) {
			if (e->xexpose.count == 0)
				draw();
			return true;
		}
		return false;
	case MotionNotify: {
		int i = card_at(e->xmotion.x_root - as.r.x, e->xmotion.y_root - as.r.y);
		if (i >= 0 && i != as.sel) {
			as.sel = i;
			draw();
		}
		return true;
	}
	case ButtonPress:
		if (e->xbutton.button == Button1 || e->xbutton.button == Button3) {
			int i = card_at(e->xbutton.x_root - as.r.x, e->xbutton.y_root - as.r.y);
			if (i >= 0 && e->xbutton.button == Button1)
				pick(i, e->xbutton.time);
			else
				assist_hide();          /* a click anywhere else: away */
		}
		return true;
	case ButtonRelease:
		return true;
	case KeyPress: {
		KeySym k = XLookupKeysym(&e->xkey, 0);
		int cols = 1;
		while (cols < as.n && as.card[cols].y == as.card[0].y)
			cols++;
		if (k == XK_Escape) {
			assist_hide();
		} else if (k == XK_Return || k == XK_KP_Enter || k == XK_space) {
			pick(as.sel, e->xkey.time);
		} else if ((k == XK_Right || k == XK_Tab) && !(e->xkey.state & (Mod4Mask | Mod1Mask | ControlMask))) {
			as.sel = (as.sel + 1) % as.n;
			draw();
		} else if (k == XK_Left && !(e->xkey.state & (Mod4Mask | Mod1Mask | ControlMask))) {
			as.sel = (as.sel + as.n - 1) % as.n;
			draw();
		} else if (k == XK_Down && !(e->xkey.state & (Mod4Mask | Mod1Mask | ControlMask))) {
			as.sel = MIN(as.n - 1, as.sel + cols);
			draw();
		} else if (k == XK_Up && !(e->xkey.state & (Mod4Mask | Mod1Mask | ControlMask))) {
			as.sel = MAX(0, as.sel - cols);
			draw();
		} else if (k == XK_Super_L || k == XK_Super_R || k == XK_Alt_L || k == XK_Alt_R || k == XK_Shift_L ||
			   k == XK_Shift_R || k == XK_Control_L || k == XK_Control_R || k == XK_Meta_L || k == XK_Meta_R) {
			/* (A modifier on its own: wait for the key with it.) */
		} else {
			/* Not for the cards: they go, and the key does what it does (Command-Option-
			 * Left again, say, to make the snapped window a third). */
			assist_hide();
			handle_key(&e->xkey);
		}
		return true;
	}
	case KeyRelease:
		return true;
	case PropertyNotify: {
		/* The screen locking (g4-lock wants the keyboard and pointer): away. */
		static Atom lock_state;
		if (!lock_state)
			lock_state = XInternAtom(dpy, "_G4_LOCK_STATE", False);
		if (e->xproperty.window == root && e->xproperty.atom == lock_state)
			assist_hide();
		return false;
	}
	}
	return false;
}

/* A window gone, moved or brought forward by something else: the cards go. */
void assist_forget(Client *c)
{
	if (as.shown && (c == NULL || c == as.snapped))
		assist_hide();
}
