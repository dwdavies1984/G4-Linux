/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Programs' windows: taking them in (a frame around each), reading what they say of
 * themselves, doing what they ask within reason, and letting them go.
 *
 * Every program is assumed to be capable of anything: its windows may vanish between
 * any two requests (the X error handler shrugs), its hints may be nonsense (they're
 * checked), and it may ignore every message sent to it (nothing waits on an answer). */
#include "wm.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>
#include <X11/extensions/shape.h>

Client *find_client(Window w)
{
	XPointer p;
	if (!w || XFindContext(dpy, w, ctx_client, &p) != 0)
		return NULL;
	return (Client *)p;
}

Client *client_of(Window w)
{
	Client *c = find_client(w);
	return c && c->win == w ? c : NULL;
}

/* ---- What a window says of itself ---- */

/* Titles in UTF-8, made valid and kept to one line. */
static char *clean_text(const char *s, size_t n)
{
	char *v = g_utf8_make_valid(s, (gssize)n);
	for (char *p = v; *p; p++)
		if ((unsigned char)*p < 0x20 || *p == 0x7f)
			*p = ' ';
	return v;
}

void read_name(Client *c)
{
	char *name = NULL;
	Atom type;
	int fmt;
	unsigned long n, left;
	unsigned char *data = NULL;
	bool as_given = false;      /* (shown just as its _NET_WM_NAME has it) */
	if (XGetWindowProperty(dpy, c->win, A(NET_WM_NAME), 0, 512, False, A(UTF8_STRING), &type, &fmt, &n, &left,
			       &data) == Success && data && n && fmt == 8) {
		name = clean_text((char *)data, n);
		as_given = !left && strlen(name) == n && !memcmp(name, data, n);
	}
	if (data)
		XFree(data);
	if (!name) {
		/* WM_NAME, in whatever encoding it's in (Latin-1, compound text...); no more
		 * of it than a title bar could show. */
		XTextProperty tp = {0};
		if (XGetWindowProperty(dpy, c->win, XA_WM_NAME, 0, 512, False, AnyPropertyType, &tp.encoding, &tp.format,
				       &tp.nitems, &left, &tp.value) == Success && tp.value && tp.nitems && tp.format == 8) {
			char **list = NULL;
			int count = 0;
			if (Xutf8TextPropertyToTextList(dpy, &tp, &list, &count) >= Success && count > 0 && list)
				name = clean_text(list[0], strlen(list[0]));
			if (list)
				XFreeStringList(list);
		}
		if (tp.value)
			XFree(tp.value);
	}
	if (!name)
		name = g_strdup("");
	if (c->name && !strcmp(c->name, name)) {
		g_free(name);
		return;
	}
	g_free(c->name);
	c->name = name;
	c->title_gen++;
	/* _NET_WM_VISIBLE_NAME only when the title shown isn't the program's own (cleaned,
	 * cut short, or from a WM_NAME in another encoding), as the EWMH has it: each write
	 * comes back here as an event, a wake-up for every title change. */
	if (!as_given) {
		XChangeProperty(dpy, c->win, A(NET_WM_VISIBLE_NAME), A(UTF8_STRING), 8, PropModeReplace,
				(unsigned char *)name, (int)strlen(name));
		c->visible_name = true;
	} else if (c->visible_name) {
		XDeleteProperty(dpy, c->win, A(NET_WM_VISIBLE_NAME));
		c->visible_name = false;
	}
}

void read_class(Client *c)
{
	XClassHint h = {0};
	g_free(c->res_name);
	g_free(c->res_class);
	c->res_name = c->res_class = NULL;
	if (XGetClassHint(dpy, c->win, &h)) {
		c->res_name = g_strdup(h.res_name ? h.res_name : "");
		c->res_class = g_strdup(h.res_class ? h.res_class : "");
		if (h.res_name)
			XFree(h.res_name);
		if (h.res_class)
			XFree(h.res_class);
	}
}

void read_normal_hints(Client *c)
{
	XSizeHints s;
	long supplied;
	if (!XGetWMNormalHints(dpy, c->win, &s, &supplied))
		s.flags = 0;
	c->base_w = c->base_h = c->min_w = c->min_h = c->max_width = c->max_height = c->inc_w = c->inc_h = 0;
	c->min_aspect = c->max_aspect = 0;
	if (s.flags & PBaseSize) {
		c->base_w = s.base_width;
		c->base_h = s.base_height;
	} else if (s.flags & PMinSize) {
		c->base_w = s.min_width;
		c->base_h = s.min_height;
	}
	if (s.flags & PMinSize) {
		c->min_w = s.min_width;
		c->min_h = s.min_height;
	} else if (s.flags & PBaseSize) {
		c->min_w = s.base_width;
		c->min_h = s.base_height;
	}
	if (s.flags & PMaxSize) {
		c->max_width = s.max_width;
		c->max_height = s.max_height;
	}
	if (s.flags & PResizeInc) {
		c->inc_w = s.width_inc;
		c->inc_h = s.height_inc;
	}
	if ((s.flags & PAspect) && s.min_aspect.x > 0 && s.min_aspect.y > 0 && s.max_aspect.x > 0 && s.max_aspect.y > 0) {
		c->min_aspect = (double)s.min_aspect.y / s.min_aspect.x;
		c->max_aspect = (double)s.max_aspect.x / s.max_aspect.y;
	}
	c->gravity = (s.flags & PWinGravity) && s.win_gravity >= ForgetGravity && s.win_gravity <= StaticGravity
		     ? s.win_gravity : NorthWestGravity;
	if (c->gravity == ForgetGravity)
		c->gravity = NorthWestGravity;
	c->us_pos = s.flags & USPosition;
	c->p_pos = s.flags & PPosition;
	/* Nonsense in, sense out. */
	c->base_w = CLAMP(c->base_w, 0, 32767);
	c->base_h = CLAMP(c->base_h, 0, 32767);
	c->min_w = CLAMP(c->min_w, 0, 32767);
	c->min_h = CLAMP(c->min_h, 0, 32767);
	c->max_width = CLAMP(c->max_width, 0, 32767);
	c->max_height = CLAMP(c->max_height, 0, 32767);
	c->inc_w = CLAMP(c->inc_w, 0, 4096);
	c->inc_h = CLAMP(c->inc_h, 0, 4096);
	if (c->inc_w == 1) c->inc_w = 0;
	if (c->inc_h == 1) c->inc_h = 0;
	if (c->max_width && c->max_width < c->min_w) c->max_width = c->min_w;
	if (c->max_height && c->max_height < c->min_h) c->max_height = c->min_h;
}

void read_wm_hints(Client *c)
{
	XWMHints *h = XGetWMHints(dpy, c->win);
	c->input = !h || !(h->flags & InputHint) || h->input;
	bool urgent = h && (h->flags & XUrgencyHint);
	c->group = h && (h->flags & WindowGroupHint) && h->window_group != root ? h->window_group : None;
	if (c->managing)
		c->start_iconic = h && (h->flags & StateHint) && h->initial_state == IconicState;
	if (h)
		XFree(h);
	if (urgent != c->urgent) {
		c->urgent = urgent;
		/* As the EWMH has it, urgency is asking for attention. */
		if (!(urgent && c->focused) && c->attention != urgent) {
			c->attention = urgent;
			if (!c->managing)
				set_net_state(c);
		}
	}
}

void read_protocols(Client *c)
{
	Atom *p = NULL;
	int n = 0;
	c->take_focus = c->can_delete = c->can_ping = c->can_sync = false;
	if (XGetWMProtocols(dpy, c->win, &p, &n)) {
		for (int i = 0; i < n; i++) {
			if (p[i] == A(WM_TAKE_FOCUS)) c->take_focus = true;
			else if (p[i] == A(WM_DELETE_WINDOW)) c->can_delete = true;
			else if (p[i] == A(NET_WM_PING)) c->can_ping = true;
			else if (p[i] == A(NET_WM_SYNC_REQUEST)) c->can_sync = true;
		}
		XFree(p);
	}
	/* (The first counter is the basic one: GTK's second is for a compositor's frame
	 * timing, which isn't asked for.) */
	long counter;
	c->sync_counter = c->can_sync && get_long_prop(c->win, A(NET_WM_SYNC_REQUEST_COUNTER), XA_CARDINAL, &counter)
			  ? (XID)CARD32(counter) : None;
	/* Two counters (the extended one too): GTK's, which leaves its window's background
	 * None (frame_client_background). */
	unsigned long nc = 0;
	long *cv = get_cardinals(c->win, A(NET_WM_SYNC_REQUEST_COUNTER), XA_CARDINAL, &nc, 2);
	c->gtk_counters = cv && nc == 2;
	if (cv)
		XFree(cv);
}

void read_transient(Client *c)
{
	Window t = None;
	if (!XGetTransientForHint(dpy, c->win, &t) || t == c->win)
		t = None;
	c->transient_for = t;
}

void read_type(Client *c)
{
	unsigned long n;
	long *v = get_cardinals(c->win, A(NET_WM_WINDOW_TYPE), XA_ATOM, &n, 16);
	int type = -1;
	for (unsigned long i = 0; v && i < n && type < 0; i++) {
		Atom a = (Atom)v[i];
		if (a == A(NET_WM_WINDOW_TYPE_DESKTOP)) type = T_DESKTOP;
		else if (a == A(NET_WM_WINDOW_TYPE_DOCK)) type = T_DOCK;
		else if (a == A(NET_WM_WINDOW_TYPE_TOOLBAR)) type = T_TOOLBAR;
		else if (a == A(NET_WM_WINDOW_TYPE_UTILITY)) type = T_UTILITY;
		else if (a == A(NET_WM_WINDOW_TYPE_SPLASH)) type = T_SPLASH;
		else if (a == A(NET_WM_WINDOW_TYPE_DIALOG)) type = T_DIALOG;
		else if (a == A(NET_WM_WINDOW_TYPE_NOTIFICATION)) type = T_NOTIFICATION;
		else if (a == A(NET_WM_WINDOW_TYPE_NORMAL)) type = T_NORMAL;
		else if (a == A(NET_WM_WINDOW_TYPE_MENU) || a == A(NET_WM_WINDOW_TYPE_DROPDOWN_MENU) ||
			 a == A(NET_WM_WINDOW_TYPE_POPUP_MENU) || a == A(NET_WM_WINDOW_TYPE_TOOLTIP) ||
			 a == A(NET_WM_WINDOW_TYPE_COMBO) || a == A(NET_WM_WINDOW_TYPE_DND))
			type = T_MENU;
	}
	if (v)
		XFree(v);
	/* None given: a window belonging to another is a dialog (as the EWMH says). */
	if (type < 0)
		type = c->transient_for ? T_DIALOG : T_NORMAL;
	c->type = type;
}

/* _MOTIF_WM_HINTS: a program that draws its own frame (GTK's header bars, players
 * and games that want none) says it wants no decorations. */
void read_motif(Client *c)
{
	unsigned long n;
	long *v = get_cardinals(c->win, A(MOTIF_WM_HINTS), AnyPropertyType, &n, 5);
	c->csd_motif = false;
	if (v && n >= 3 && (v[0] & 2)) {
		long d = v[2];
		/* No title wanted: none at all, or (without "all") no title bit. */
		c->csd_motif = d == 0 || (!(d & 1) && !(d & 8));
	}
	if (v)
		XFree(v);
}

void read_frame_style(Client *c)
{
	Atom type;
	int fmt;
	unsigned long n, after;
	unsigned char *v = NULL;
	c->frame_style = FS_USUAL;
	c->row_h = 52;
	if (XGetWindowProperty(dpy, c->win, A(G4_FRAME_STYLE), 0, 8, False, A(UTF8_STRING), &type, &fmt, &n, &after, &v) == Success &&
	    v && fmt == 8) {
		if (n == 7 && !memcmp(v, "unified", 7))
			c->frame_style = FS_UNIFIED;
		else if (n == 4 && !memcmp(v, "dark", 4))
			c->frame_style = FS_DARK;
		else if (n >= 10 && !memcmp(v, "integrated", 10)) {
			c->frame_style = FS_INTEGRATED;
			if (n > 11 && v[10] == ':') {
				char num[8] = "";
				memcpy(num, v + 11, MIN(n - 11, sizeof num - 1));
				int r = atoi(num);
				if (r >= 24 && r <= 120)
					c->row_h = r;
			}
		}
	}
	if (v)
		XFree(v);
}

void read_frame_bg(Client *c)
{
	unsigned long n;
	long *v = get_cardinals(c->win, A(G4_FRAME_BG), XA_CARDINAL, &n, 1);
	c->frame_bg = v && n >= 1 ? (unsigned long)v[0] & 0xffffffffUL : 0;
	if (v)
		XFree(v);
}

void read_strut(Client *c)
{
	unsigned long n;
	long *v = get_cardinals(c->win, A(NET_WM_STRUT_PARTIAL), XA_CARDINAL, &n, 12);
	memset(c->strut, 0, sizeof c->strut);
	if (v && n >= 12) {
		memcpy(c->strut, v, sizeof c->strut);
	} else {
		if (v)
			XFree(v);
		v = get_cardinals(c->win, A(NET_WM_STRUT), XA_CARDINAL, &n, 4);
		if (v && n >= 4) {
			for (int i = 0; i < 4; i++)
				c->strut[i] = v[i];
			c->strut[5] = c->strut[7] = sh - 1;
			c->strut[9] = c->strut[11] = sw - 1;
		}
	}
	if (v)
		XFree(v);
	c->has_strut = false;
	for (int i = 0; i < 4; i++) {
		if (c->strut[i] < 0 || c->strut[i] > 4096)
			c->strut[i] = 0;
		c->has_strut |= c->strut[i] > 0;
	}
}

void read_user_time(Client *c)
{
	Window uw = get_window_prop(c->win, A(NET_WM_USER_TIME_WINDOW));
	if (uw && uw != c->user_time_win && uw != c->win) {
		/* GTK keeps the time on a little window of its own: watch that one too. */
		if (c->user_time_win && c->user_time_win != c->win)
			XDeleteContext(dpy, c->user_time_win, ctx_client);
		c->user_time_win = uw;
		XSelectInput(dpy, uw, PropertyChangeMask);
		XSaveContext(dpy, uw, ctx_client, (XPointer)c);
	} else if (!uw && !c->user_time_win) {
		c->user_time_win = c->win;
	}
	c->user_time_stale = true;
	user_time_fresh(c);
}

/* Its _NET_WM_USER_TIME as it is now. Read when a decision wants it (a window asking to
 * come forward, the one in front changing), not each time it changes: a program sets it
 * at every click and key, and reading it then cost a round trip, two wake-ups, each time,
 * for nothing most of the time. */
void user_time_fresh(Client *c)
{
	if (!c || !c->user_time_stale)
		return;
	c->user_time_stale = false;
	long t;
	if (get_long_prop(c->user_time_win ? c->user_time_win : c->win, A(NET_WM_USER_TIME), XA_CARDINAL, &t)) {
		c->user_time = CARD32(t);
		c->has_user_time = true;
		if (c == active && c->user_time > last_user_time)
			last_user_time = c->user_time;
	}
}

void read_gtk_extents(Client *c)
{
	unsigned long n;
	long *v = get_cardinals(c->win, A(GTK_FRAME_EXTENTS), XA_CARDINAL, &n, 4);
	c->csd = (Extents){0, 0, 0, 0};
	if (v && n >= 4) {
		c->csd.l = (int)CLAMP(v[0], 0, 200);
		c->csd.r = (int)CLAMP(v[1], 0, 200);
		c->csd.t = (int)CLAMP(v[2], 0, 200);
		c->csd.b = (int)CLAMP(v[3], 0, 200);
	}
	if (v)
		XFree(v);
}

/* The program's icon at a size (square): of the sizes it gives, the smallest at least
 * that big (or the largest), scaled to it. NULL if it gives none. */
cairo_surface_t *client_icon(Client *c, int size)
{
	unsigned long n;
	long *v = get_cardinals(c->win, A(NET_WM_ICON), XA_CARDINAL, &n, 1L << 20);
	if (!v)
		return NULL;
	long *best = NULL;
	long bw = 0, bh = 0;
	for (unsigned long i = 0; i + 2 <= n;) {
		long w = v[i], h = v[i + 1];
		if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || (unsigned long)(w * h) > n - i - 2)
			break;
		bool better = !best || (bw < size ? w > bw : (w >= size && w < bw));
		if (better) {
			best = v + i;
			bw = w;
			bh = h;
		}
		i += 2 + (unsigned long)(w * h);
	}
	cairo_surface_t *out = NULL;
	if (best) {
		cairo_surface_t *src = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)bw, (int)bh);
		unsigned char *d = cairo_image_surface_get_data(src);
		int stride = cairo_image_surface_get_stride(src);
		cairo_surface_flush(src);
		for (long y = 0; y < bh; y++) {
			uint32_t *row = (uint32_t *)(d + y * stride);
			for (long x = 0; x < bw; x++) {
				unsigned long p = (unsigned long)best[2 + y * bw + x];
				unsigned a = (p >> 24) & 0xff, r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
				/* cairo wants its colours premultiplied by the alpha. */
				r = r * a / 255;
				g = g * a / 255;
				b = b * a / 255;
				row[x] = (uint32_t)a << 24 | r << 16 | g << 8 | b;
			}
		}
		cairo_surface_mark_dirty(src);
		out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
		cairo_t *cr = cairo_create(out);
		cairo_scale(cr, (double)size / bw, (double)size / bh);
		cairo_set_source_surface(cr, src, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), bw > size ? CAIRO_FILTER_GOOD : CAIRO_FILTER_FAST);
		cairo_paint(cr);
		cairo_destroy(cr);
		cairo_surface_destroy(src);
	}
	XFree(v);
	return out;
}

/* The program's icon for the title bar, 16 pixels square. */
void read_icon(Client *c)
{
	if (c->icon)
		cairo_surface_destroy(c->icon);
	c->icon = client_icon(c, 16);
	c->title_gen++;
}

static void read_pid(Client *c)
{
	long p;
	c->pid = get_long_prop(c->win, A(NET_WM_PID), XA_CARDINAL, &p) && p > 0 ? (pid_t)p : 0;
}

/* ---- Kinds of window ---- */

bool resizable(Client *c)
{
	if (c->type == T_DOCK || c->type == T_DESKTOP || c->type == T_SPLASH || c->type == T_MENU)
		return false;
	bool fixed_w = c->max_width && c->max_width == c->min_w, fixed_h = c->max_height && c->max_height == c->min_h;
	return !(fixed_w && fixed_h);
}

bool wants_decoration(Client *c)
{
	switch (c->type) {
	case T_DOCK: case T_DESKTOP: case T_SPLASH: case T_MENU: case T_NOTIFICATION:
		return false;
	}
	if (c->csd_motif)
		return false;
	return !(c->csd.l || c->csd.r || c->csd.t || c->csd.b);
}

bool focusable(Client *c)
{
	if (c->type == T_DOCK || c->type == T_MENU || c->type == T_NOTIFICATION)
		return false;
	return c->input || c->take_focus;
}

/* The window this one belongs to (a dialog's), or NULL. A window belonging to the
 * root, or a dialog with no window named, belongs to its whole group: the one of them
 * most recently in front. */
Client *owner_of(Client *c)
{
	if (c->transient_for && c->transient_for != root) {
		Client *p = client_of(c->transient_for);
		if (!p || p == c)
			return NULL;
		/* No rings: a window belonging to one that belongs to it. */
		Client *q = p;
		for (int i = 0; q && i < 32; i++) {
			if (q == c)
				return NULL;
			q = q->transient_for && q->transient_for != root ? client_of(q->transient_for) : NULL;
		}
		return p;
	}
	if (!c->group || !(c->transient_for == root || c->type == T_DIALOG))
		return NULL;
	for (int i = nstack - 1; i >= 0; i--) {
		Client *o = stack[i];
		if (o != c && o->group == c->group && !o->transient_for && o->type != T_DIALOG &&
		    o->type != T_DOCK && o->type != T_DESKTOP && !o->minimised)
			return o;
	}
	return NULL;
}

bool is_visible_here(Client *c)
{
	return !c->minimised && (c->desktop == ALL_DESKTOPS || c->desktop == cur_desktop);
}

/* ---- Geometry ---- */

/* Where a frame goes for a program window asking to be at (rx, ry) (where it would be
 * with no frame), by its gravity: the point the gravity names stays put. */
static void gravitate(Client *c, int g, int rx, int ry, int w, int h, int *fx, int *fy)
{
	int fw = w + c->ext.l + c->ext.r, fh = h + c->ext.t + c->ext.b;
	int tw = w + 2 * c->old_bw, th = h + 2 * c->old_bw;
	switch (g) {
	case NorthGravity: case CenterGravity: case SouthGravity: *fx = rx + tw / 2 - fw / 2; break;
	case NorthEastGravity: case EastGravity: case SouthEastGravity: *fx = rx + tw - fw; break;
	case StaticGravity: *fx = rx + c->old_bw - c->ext.l; break;
	default: *fx = rx; break;
	}
	switch (g) {
	case WestGravity: case CenterGravity: case EastGravity: *fy = ry + th / 2 - fh / 2; break;
	case SouthWestGravity: case SouthGravity: case SouthEastGravity: *fy = ry + th - fh; break;
	case StaticGravity: *fy = ry + c->old_bw - c->ext.t; break;
	default: *fy = ry; break;
	}
}

/* The other way: where to leave a program window, frame gone, so that taking it in
 * again puts its frame back where it was. */
static void ungravitate(Client *c, int g, int *rx, int *ry)
{
	int fw = frame_width(c), fh = frame_height(c);
	int tw = c->w + 2 * c->old_bw, th = c->h + 2 * c->old_bw;
	switch (g) {
	case NorthGravity: case CenterGravity: case SouthGravity: *rx = c->x + fw / 2 - tw / 2; break;
	case NorthEastGravity: case EastGravity: case SouthEastGravity: *rx = c->x + fw - tw; break;
	case StaticGravity: *rx = c->x + c->ext.l - c->old_bw; break;
	default: *rx = c->x; break;
	}
	switch (g) {
	case WestGravity: case CenterGravity: case EastGravity: *ry = c->y + fh / 2 - th / 2; break;
	case SouthWestGravity: case SouthGravity: case SouthEastGravity: *ry = c->y + fh - th; break;
	case StaticGravity: *ry = c->y + c->ext.t - c->old_bw; break;
	default: *ry = c->y; break;
	}
}

/* A size within what the program allows: its minimum and maximum, and (resized by a
 * person) its steps and shape (a terminal's whole characters). */
void constrain_size(Client *c, int *w, int *h, bool by_user)
{
	int ww = MAX(*w, 1), hh = MAX(*h, 1);
	int minw = c->min_w, minh = c->min_h;
	if (by_user) {
		/* Not so small the title bar's lights won't fit. */
		if (c->decorated)
			minw = MAX(minw, 100 - c->ext.l - c->ext.r);
		minh = MAX(minh, 20);
		bool base_is_min = c->base_w == c->min_w && c->base_h == c->min_h;
		if (!base_is_min) {
			ww -= c->base_w;
			hh -= c->base_h;
		}
		if (c->min_aspect > 0 && c->max_aspect > 0 && ww > 0 && hh > 0) {
			if (c->max_aspect < (double)ww / hh)
				ww = (int)(hh * c->max_aspect + 0.5);
			else if (c->min_aspect < (double)hh / ww)
				hh = (int)(ww * c->min_aspect + 0.5);
		}
		if (base_is_min) {
			ww -= c->base_w;
			hh -= c->base_h;
		}
		if (c->inc_w && ww > 0)
			ww -= ww % c->inc_w;
		if (c->inc_h && hh > 0)
			hh -= hh % c->inc_h;
		ww += c->base_w;
		hh += c->base_h;
	}
	ww = MAX(ww, minw);
	hh = MAX(hh, minh);
	if (c->max_width)
		ww = MIN(ww, c->max_width);
	if (c->max_height)
		hh = MIN(hh, c->max_height);
	*w = MAX(ww, 1);
	*h = MAX(hh, 1);
}

/* ICCCM: a program is told where its window is on the screen whenever the frame moves
 * (X would only tell it where it is in the frame, which never changes). */
void send_configure(Client *c)
{
	XEvent e;
	memset(&e, 0, sizeof e);
	e.xconfigure.type = ConfigureNotify;
	e.xconfigure.event = c->win;
	e.xconfigure.window = c->win;
	e.xconfigure.x = c->x + c->ext.l;
	e.xconfigure.y = c->y + c->ext.t;
	e.xconfigure.width = c->w;
	e.xconfigure.height = c->h;
	e.xconfigure.border_width = 0;
	e.xconfigure.above = None;
	e.xconfigure.override_redirect = False;
	XSendEvent(dpy, c->win, False, StructureNotifyMask, &e);
}

/* Put the frame at (x, y) with the program's window w x h inside. */
void move_resize(Client *c, int x, int y, int w, int h)
{
	w = CLAMP(w, 1, 32767);
	h = CLAMP(h, 1, 32767);
	x = CLAMP(x, -32000, 32000);
	y = CLAMP(y, -32000, 32000);
	bool resized = w != c->aw || h != c->ah || memcmp(&c->ext, &c->aext, sizeof c->ext);
	bool moved = x != c->ax || y != c->ay;
	c->x = x;
	c->y = y;
	c->w = w;
	c->h = h;
	if (resized) {
		frame_layout(c);
	} else if (moved) {
		XMoveWindow(dpy, c->frame, x, y);
		XMoveWindow(dpy, c->grip, x - GRIP, y - GRIP);
	}
	c->ax = x;
	c->ay = y;
	c->aw = w;
	c->ah = h;
	c->aext = c->ext;
	if (resized || moved)
		send_configure(c);
	park_check(c);
}

/* Dragged with the compositor's jelly on (input.c): where it's going said at once, on
 * its frame (_G4_MOVE_TO x y: the compositor draws it there), and the real move (a
 * ConfigureWindow, the program told, every window's clip worked out again: X took 38 ms
 * a frame on the 12-inch PowerBook at 51 moves a second) made only now and then
 * (move_catch_up). Let go: the last real move, then the property deleted, in that order,
 * so nothing jumps (move_said_done). */
void move_say(Client *c, int x, int y)
{
	c->x = CLAMP(x, -32000, 32000);
	c->y = CLAMP(y, -32000, 32000);
	long v[2] = {c->x, c->y};
	XChangeProperty(dpy, c->frame, A(G4_MOVE_TO), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)v, 2);
	c->move_said = true;
}

void move_catch_up(Client *c)
{
	if (c->x != c->ax || c->y != c->ay)
		move_resize(c, c->x, c->y, c->w, c->h);
}

void move_said_done(Client *c)
{
	move_catch_up(c);
	if (c->move_said) {
		XDeleteProperty(dpy, c->frame, A(G4_MOVE_TO));
		c->move_said = false;
	}
}

/* A program asking for its window to move or change size (ConfigureRequest, or
 * _NET_MOVERESIZE_WINDOW): granted, within its limits and the screen's, unless it is
 * zoomed or full screen (it is told where it stays). */
void request_geometry(Client *c, unsigned mask, int x, int y, int w, int h, int gravity)
{
	/* (Snapped, its place is the person's choice, as full screen is: it keeps it.) */
	if (c->fullscreen || c->snap) {
		send_configure(c);
		return;
	}
	int nw = (mask & CWWidth) ? w : c->w, nh = (mask & CWHeight) ? h : c->h;
	if (c->max_h)
		nw = c->w;
	if (c->max_v)
		nh = c->h;
	constrain_size(c, &nw, &nh, false);
	int g = gravity ? gravity : c->gravity;
	int fx = c->x, fy = c->y;
	if (mask & (CWX | CWY)) {
		int rx, ry;
		ungravitate(c, g, &rx, &ry);
		if (mask & CWX) rx = x;
		if (mask & CWY) ry = y;
		gravitate(c, g, rx, ry, nw, nh, &fx, &fy);
	} else if (nw != c->w || nh != c->h) {
		/* A new size alone: the point its gravity names stays where it is. */
		int dw = nw - c->w, dh = nh - c->h;
		switch (g) {
		case NorthGravity: case CenterGravity: case SouthGravity: fx -= dw / 2; break;
		case NorthEastGravity: case EastGravity: case SouthEastGravity: fx -= dw; break;
		}
		switch (g) {
		case WestGravity: case CenterGravity: case EastGravity: fy -= dh / 2; break;
		case SouthWestGravity: case SouthGravity: case SouthEastGravity: fy -= dh; break;
		}
	}
	if (c->max_h)
		fx = c->x;
	if (c->max_v)
		fy = c->y;
	debug("0x%lx asks for %dx%d+%d+%d: frame at %d,%d", c->win, nw, nh, x, y, fx, fy);
	move_resize(c, fx, fy, nw, nh);
	clamp_to_workarea(c);
	if (!(c->max_v || c->max_h))
		c->have_saved = false;
	send_configure(c);
}

void configure_request(XConfigureRequestEvent *e)
{
	Client *c = client_of(e->window);
	if (!c && (c = find_client(e->window))) {
		/* One of our frames, asked of by another program (a pager, xdotool): only
		 * bringing forward or sending back is done; the frame's place is ours. */
		if (e->value_mask & CWStackMode) {
			if (e->detail == Below || e->detail == BottomIf)
				lower_client(c);
			else
				raise_client(c);
		}
		return;
	}
	if (!c) {
		/* Not ours (not yet mapped, or not to be managed): as asked. */
		XWindowChanges wc = {e->x, e->y, e->width, e->height, e->border_width, e->above, e->detail};
		XConfigureWindow(dpy, e->window, (unsigned)e->value_mask, &wc);
		return;
	}
	if (e->value_mask & CWBorderWidth)
		c->old_bw = e->border_width;       /* kept for when it leaves; in a frame it has none */
	if (e->value_mask & CWStackMode) {
		if (e->detail == Below || e->detail == BottomIf) {
			lower_client(c);
		} else if (!active || active == c || !c->visible || (active->res_class && c->res_class &&
				!strcmp(active->res_class, c->res_class)) || owner_of(c) == active) {
			/* Brought forward only by itself or its own program's window in front:
			 * no program pushes over what the person is working in. */
			raise_client(c);
		}
	}
	unsigned geo = (unsigned)e->value_mask & (CWX | CWY | CWWidth | CWHeight);
	if (geo)
		request_geometry(c, geo, e->x, e->y, e->width, e->height, 0);
	else
		send_configure(c);
}

/* Zoomed, full screen, or neither: the size that goes with it. */
void refit(Client *c)
{
	if (c->fullscreen) {
		Rect m = monitor_of(c);
		move_resize(c, m.x, m.y, m.w, m.h);
		return;
	}
	if (c->snap) {
		snap_refit(c, false);
		return;
	}
	if (!c->max_v && !c->max_h)
		return;
	Rect wa = workarea_of(monitor_of(c));
	int x = c->x, y = c->y, w = c->w, h = c->h;
	if (c->max_h) {
		x = wa.x - c->csd.l;
		w = wa.w + c->csd.l + c->csd.r - c->ext.l - c->ext.r;
	}
	if (c->max_v) {
		y = wa.y - c->csd.t;
		h = wa.h + c->csd.t + c->csd.b - c->ext.t - c->ext.b;
	}
	/* (Its steps ignored: zoomed, it fills the work area, a terminal padding the rest.) */
	constrain_size(c, &w, &h, false);
	move_resize(c, x, y, w, h);
}

void set_maximised(Client *c, bool v, bool h)
{
	if (c->type == T_DOCK || c->type == T_DESKTOP)
		return;
	if ((v || h) && !resizable(c))
		v = h = false;
	if (v == c->max_v && h == c->max_h)
		return;
	/* The size before: kept once (a snapped window's is the one from before the snap). */
	if (!c->max_v && !c->max_h && !c->fullscreen && !c->snap) {
		c->saved = (Rect){c->x, c->y, c->w, c->h};
		c->have_saved = true;
	}
	if (v || h)
		snap_set(c, SNAP_NONE);
	bool was_v = c->max_v, was_h = c->max_h;
	c->max_v = v;
	c->max_h = h;
	if (!c->fullscreen) {
		if (c->have_saved) {
			/* Unzoomed one way or both: that way back to its size before. */
			int x = c->x, y = c->y, w = c->w, hh = c->h;
			if (was_h && !h) { x = c->saved.x; w = c->saved.w; }
			if (was_v && !v) { y = c->saved.y; hh = c->saved.h; }
			move_resize(c, x, y, w, hh);
		}
		refit(c);
		if (!v && !h)
			clamp_to_workarea(c);
	}
	set_net_state(c);
	frame_update_grip(c);
	debug("0x%lx zoomed: %s%s", c->win, v ? "v" : "", h ? "h" : "");
}

void set_fullscreen(Client *c, bool on)
{
	if (on == c->fullscreen || c->type == T_DOCK || c->type == T_DESKTOP)
		return;
	if (on) {
		c->saved_fs = (Rect){c->x, c->y, c->w, c->h};
		c->have_saved_fs = true;
		Rect m = monitor_of(c);
		c->fullscreen = true;
		update_decoration(c);
		move_resize(c, m.x, m.y, m.w, m.h);
	} else {
		c->fullscreen = false;
		update_decoration(c);
		if (c->have_saved_fs)
			move_resize(c, c->saved_fs.x, c->saved_fs.y, c->saved_fs.w, c->saved_fs.h);
		refit(c);
	}
	set_net_state(c);
	set_g4_frame(c);
	frame_update_grip(c);
	dirty_stack = true;
	debug("0x%lx full screen: %d", c->win, on);
}

/* The frame dressed as the window now wants: a title bar or none (full screen: none).
 * The program's window stays where it is on the screen; the frame moves around it. */
void update_decoration(Client *c)
{
	c->decorated = wants_decoration(c);
	Extents e = c->decorated && !c->fullscreen ? decor_extents(c) : (Extents){0, 0, 0, 0};
	if (memcmp(&e, &c->ext, sizeof e)) {
		c->x += c->ext.l - e.l;
		c->y += c->ext.t - e.t;
		c->ext = e;
	}
	frame_decorate(c);
	frame_client_background(c);
	if (c->decorated && !c->icon && !c->managing)
		read_icon(c);
	move_resize(c, c->x, c->y, c->w, c->h);
	frame_shape(c);
	set_frame_extents(c->win, c->ext);
	set_g4_frame(c);
	frame_update_grip(c);
	set_allowed_actions(c);
}

/* ---- Showing and hiding ---- */

void show_client(Client *c)
{
	if (c->visible)
		return;
	c->visible = true;
	if (c->parked) {
		/* (Mapped all along: back in its place in the stack, the pointer reaching it.) */
		c->parked = false;
		frame_shape(c);
	} else {
		XMapWindow(dpy, c->win);
		XMapWindow(dpy, c->frame);
	}
	frame_update_grip(c);
	dirty_stack = true;
}

/* Unmapped (minimised; or another workspace's, when it can't be parked): the frame
 * first, then the program's window, whose unmapping we expect and don't take for its
 * going. */
void hide_client(Client *c)
{
	if (!c->visible && !c->parked)
		return;
	c->visible = false;
	if (c->parked) {
		c->parked = false;
		frame_shape(c);         /* (its input shape back, for when it's shown) */
	}
	XUnmapWindow(dpy, c->frame);
	XUnmapWindow(dpy, c->grip);
	c->ignore_unmap++;
	XUnmapWindow(dpy, c->win);
}

/* Another workspace's window, parked rather than unmapped: still mapped, so its picture
 * lives on (unmapped, X throws it away, and coming back its program drew all of it again
 * while the cube turned: 19 frames a second on the 12-inch PowerBook, X taking 55 ms a
 * frame). The compositor draws only the workspace shown (_NET_WM_DESKTOP), and its faces
 * of the cube and the Spaces bar from these windows. It's kept out of the way: below
 * everything, the desktop too (restack); the pointer passes it by (an empty input shape:
 * frame_shape); the keyboard never goes to it (it isn't visible, and taking it itself, it
 * is given back: FocusIn). WM_STATE stays Normal, _NET_WM_STATE without HIDDEN, as before.
 * Only with a compositor (nothing else keeps it off the screen), and not minimised (the
 * Dock's: IconicState, unmapped), full screen or covering the screen (the compositor
 * would take it for a full-screen game and give the screen to X): those are unmapped. */
static bool park_ok(Client *c)
{
	if (!compositing || !has_shape || c->minimised || c->fullscreen)
		return false;
	return !(c->x <= 0 && c->y <= 0 && c->x + frame_width(c) >= sw && c->y + frame_height(c) >= sh);
}

void park_client(Client *c)
{
	if (c->parked)
		return;
	if (!park_ok(c)) {
		hide_client(c);
		return;
	}
	bool mapped = c->visible;
	c->visible = false;
	c->parked = true;
	frame_shape(c);
	frame_update_grip(c);
	dirty_stack = true;
	if (!mapped) {
		/* (Unmapped till now: mapped below everything.) */
		restack();
		XMapWindow(dpy, c->win);
		XMapWindow(dpy, c->frame);
	}
}

/* Parked, and now it can't be (gone full screen; the compositor gone): unmapped. */
void park_check(Client *c)
{
	if (c->parked && !park_ok(c))
		hide_client(c);
}

static void minimise_tree(Client *c, bool with_owner)
{
	if (c->minimised)
		return;
	c->minimised = true;
	c->min_with_owner = with_owner;
	/* WM_STATE first: the compositor reads it when the frame goes, to play the Genie. */
	set_wm_state(c, IconicState);
	set_net_state(c);
	hide_client(c);
	for (Client *t = clients; t; t = t->next)
		if (t != c && !t->minimised && owner_of(t) == c)
			minimise_tree(t, true);
}

void minimise(Client *c)
{
	if (c->type == T_DOCK || c->type == T_DESKTOP || c->minimised)
		return;
	/* A dialog goes into the Dock with its window. */
	Client *o;
	for (int i = 0; i < 32 && (o = owner_of(c)) && !o->minimised; i++)
		c = o;
	debug("0x%lx minimised", c->win);
	assist_forget(c);
	minimise_tree(c, false);
	if (active && !active->visible)
		focus_fallback(active, last_time);
	dirty_lists = true;
}

static void restore_tree(Client *c)
{
	c->minimised = false;
	c->min_with_owner = false;
	set_wm_state(c, NormalState);
	set_net_state(c);
	if (is_visible_here(c))
		show_client(c);
	if (c->snap)
		snap_refit(c, false);       /* (its neighbours may have moved while it was away) */
	for (Client *t = clients; t; t = t->next)
		if (t != c && t->minimised && t->min_with_owner && owner_of(t) == c)
			restore_tree(t);
}

void restore(Client *c)
{
	if (!c->minimised)
		return;
	debug("0x%lx restored", c->win);
	restore_tree(c);
	dirty_stack = dirty_lists = true;
}

/* ---- Closing ---- */

void close_client(Client *c, Time t)
{
	if (!t)
		t = server_time();      /* (a real time: it decides whether a program has stopped) */
	if (!c->can_delete) {
		/* It never said it can be asked: the ICCCM's last resort. */
		say("closing 0x%lx (%s), which can't be asked: its connection is ended", c->win,
		    c->res_class ? c->res_class : "?");
		XKillClient(dpy, c->win);
		return;
	}
	/* Asked before, and not answering pings since: it has stopped. A second close
	 * ends it, as the Mac's Force Quit would. */
	if (c->close_asked && c->can_ping && c->ping_sent && c->ping_answer != c->ping_sent &&
	    t - c->close_asked > 3000) {
		say("0x%lx (%s) isn't responding: its connection is ended", c->win, c->res_class ? c->res_class : "?");
		XKillClient(dpy, c->win);
		return;
	}
	send_protocol(c, A(WM_DELETE_WINDOW), t);
	if (c->can_ping && (!c->close_asked || c->ping_answer == c->ping_sent))
		ping_client(c, t);
	if (!c->close_asked)
		c->close_asked = t;
	/* Still open in five seconds, and not answering: Force Quit offered (forcequit.c). */
	fq_watch_close(c);
}

/* ---- Taking a window in ---- */

static Client *client_new(Window w, XWindowAttributes *wa)
{
	Client *c = calloc(1, sizeof *c);
	if (!c)
		return NULL;
	c->win = w;
	c->managing = true;
	c->w = wa->width;
	c->h = wa->height;
	c->old_bw = wa->border_width;
	c->depth = wa->depth;
	c->visual = wa->visual;
	c->pressed = -1;
	c->ax = c->ay = -99999;
	return c;
}

void manage(Window w, bool adopting)
{
	XWindowAttributes wa;
	if (!w || w == root || w == wmwin || find_client(w))
		return;
	unsigned long serial = NextRequest(dpy);
	assist_forget(NULL);                /* (a new window: Snap Assist's cards go) */
	if (!adopting)
		show_desktop(false);        /* (and the desktop shown is covered again) */
	XGrabServer(dpy);
	if (!XGetWindowAttributes(dpy, w, &wa) || wa.override_redirect || wa.class == InputOnly) {
		debug("0x%lx: not to be managed (gone, override-redirect or input-only)", w);
		XUngrabServer(dpy);
		return;
	}
	if (adopting && wa.map_state != IsViewable) {
		long st;
		if (!get_long_prop(w, A(WM_STATE), A(WM_STATE), &st) || st != IconicState) {
			XUngrabServer(dpy);
			return;
		}
	}
	Client *c = client_new(w, &wa);
	if (!c) {
		XUngrabServer(dpy);
		return;
	}
	c->serial = serial;
	/* (A window of g4-wm's own (Force Quit's) keeps what it asked for too: the masks are
	 * per connection, and this is the same one.) */
	XSelectInput(dpy, w, PropertyChangeMask | FocusChangeMask | (fq_is_own(w) ? wa.your_event_mask : 0));
	if (has_shape) {
		int bs, cs, xb, yb, xc, yc;
		unsigned wb, hb, wc, hc;
		XShapeSelectInput(dpy, w, ShapeNotifyMask);
		c->shaped = XShapeQueryExtents(dpy, w, &bs, &xb, &yb, &wb, &hb, &cs, &xc, &yc, &wc, &hc) && bs;
	}
	read_class(c);
	read_name(c);
	read_protocols(c);
	read_wm_hints(c);
	read_normal_hints(c);
	read_transient(c);
	read_type(c);
	read_motif(c);
	read_frame_style(c);
	read_frame_bg(c);
	read_net_state(c);
	read_strut(c);
	read_user_time(c);
	read_pid(c);
	read_gtk_extents(c);
	long iconic_before = 0;
	if (adopting) {
		get_long_prop(w, A(WM_STATE), A(WM_STATE), &iconic_before);
		snap_load(c);            /* (snapped before a restart: still) */
	}

	/* Its workspace: its window's, one it asked for, or the one shown. Panels and
	 * the desktop are on all of them. */
	Client *o = owner_of(c);
	long d;
	if (c->type == T_DOCK || c->type == T_DESKTOP)
		c->desktop = ALL_DESKTOPS;
	else if (o)
		c->desktop = o->desktop;
	else if (get_long_prop(w, A(NET_WM_DESKTOP), XA_CARDINAL, &d) &&
		 (CARD32(d) < ndesktops || CARD32(d) == ALL_DESKTOPS))
		c->desktop = CARD32(d);
	else
		c->desktop = c->sticky ? ALL_DESKTOPS : cur_desktop;
	c->sticky = c->desktop == ALL_DESKTOPS;

	bool want_fs = c->fullscreen, want_v = c->max_v, want_h = c->max_h;
	c->fullscreen = c->max_v = c->max_h = false;
	c->decorated = wants_decoration(c);
	c->ext = c->decorated ? decor_extents(c) : (Extents){0, 0, 0, 0};
	gravitate(c, c->gravity, wa.x, wa.y, c->w, c->h, &c->x, &c->y);
	if (!adopting) {
		int cw = c->w, ch = c->h;
		constrain_size(c, &cw, &ch, false);
		c->w = cw;
		c->h = ch;
		place(c);
	}

	frame_create(c);
	if (!fq_is_own(w))
		XAddToSaveSet(dpy, w);     /* (X refuses it for a window of g4-wm's own) */
	XSetWindowBorderWidth(dpy, w, 0);
	XReparentWindow(dpy, w, c->frame, c->ext.l, c->ext.t);
	if (c->title && c->frame_style == FS_INTEGRATED)
		XRaiseWindow(dpy, c->title);        /* (the lights over the program's window, which reaches the top) */

	XSaveContext(dpy, w, ctx_client, (XPointer)c);
	c->next = clients;
	clients = c;
	stack_add(c);
	update_decoration(c);
	set_desktop_prop(c);
	if (want_fs)
		set_fullscreen(c, true);
	if (want_v || want_h) {
		/* (Zoomed before a restart: the size from before that, kept too.) */
		Rect kept = c->saved;
		bool had = c->have_saved;
		set_maximised(c, want_v, want_h);
		if (had) {
			c->saved = kept;
			c->have_saved = true;
		}
	}
	c->minimised = adopting ? iconic_before == IconicState : c->start_iconic;
	set_wm_state(c, c->minimised ? IconicState : NormalState);
	set_net_state(c);
	grab_buttons(c, false);
	if (wa.map_state == IsViewable) {
		/* (Taken in from before: already mapped.) */
		c->visible = true;
		XMapWindow(dpy, c->frame);
		frame_update_grip(c);
		if (!is_visible_here(c))
			park_client(c);
	} else if (is_visible_here(c)) {
		show_client(c);
	}
	/* (The server held until now: everything asked of the window, its map above all,
	 * is done while it's still this window. Let go sooner, a program destroying it and
	 * making another at once that gets the same id could have the new one mapped here,
	 * unmanaged.) */
	XUngrabServer(dpy);
	c->managing = false;
	/* Its icon, for the title bar (it may be large: read with the server let go). */
	if (c->decorated) {
		read_icon(c);
		frame_redraw(c);
	}
	c->never_focused = true;
	if (c->has_strut)
		dirty_workarea = true;
	apps_note_new();                /* (its program's icon read while nothing's happening) */
	fq_changed();
	dirty_stack = dirty_lists = true;
	debug("managing 0x%lx \"%s\" (%s) type %d %dx%d+%d+%d%s%s", w, c->name, c->res_class ? c->res_class : "?",
	      c->type, c->w, c->h, c->x, c->y, c->decorated ? " framed" : "", c->minimised ? " minimised" : "");

	if (adopting)
		return;
	if (!c->visible) {
		/* Opened on a workspace not shown (a dialog of a window there): it asks for
		 * attention, so the Dock can say so. */
		if (!c->minimised && (c->type == T_NORMAL || c->type == T_DIALOG || c->type == T_UTILITY)) {
			c->attention = true;
			set_net_state(c);
		}
		return;
	}
	if (focus_allowed(c)) {
		/* In front; and the keyboard, if it takes it (a splash screen shows, but the
		 * keyboard stays where it is). */
		raise_client(c);
		if (focusable(c) && c->type != T_SPLASH)
			focus_client(c, last_time);
	} else {
		/* Not given focus: it waits behind the window in front, asking for attention. */
		debug("0x%lx: not given the focus (0x%lx in front)", c->win, active ? active->win : 0);
		stack_below_active(c);
		if (c->type != T_DOCK && c->type != T_DESKTOP && c->type != T_MENU && c->type != T_SPLASH &&
		    c->type != T_NOTIFICATION) {
			c->attention = true;
			set_net_state(c);
		}
	}
}

void map_request(Window w)
{
	Client *c = client_of(w);
	debug("map request 0x%lx%s", w, c ? " (managed)" : find_client(w) ? " (one of ours)" : "");
	if (!c) {
		manage(w, false);
		return;
	}
	/* Mapped again by the program while minimised: shown, in front. */
	if (c->minimised) {
		restore(c);
		if (is_visible_here(c) && focus_allowed(c))
			activate(c, last_time, false);
	}
}

/* ---- Letting a window go ---- */

static Bool is_destroy_of(Display *d, XEvent *e, XPointer arg)
{
	(void)d;
	return e->type == DestroyNotify && e->xdestroywindow.window == *(Window *)arg;
}

void unmanage(Client *c, int how)
{
	debug("letting go of 0x%lx (%s)", c->win, how == U_DESTROYED ? "destroyed" : how == U_EXITING ? "leaving" : "withdrawn");
	drag_forget(c);
	cycle_forget(c);
	assist_forget(c);
	switcher_forget(c);
	fq_forget(c);
	bool was_active = c == active;
	Client *next = was_active && how != U_EXITING ? next_focus(c) : NULL;
	if (was_active) {
		/* (Not left pointing at a window that's gone. Starting afresh, it stays: the
		 * next one gives that window the focus back.) */
		active = NULL;
		if (how != U_EXITING)
			set_active_prop();
	}

	XGrabServer(dpy);
	if (how == U_WITHDRAWN) {
		/* Gone already (destroyed, the event not yet read)? Then its id may already
		 * name another window, a new one: not to be touched. (With the server held,
		 * nothing can change between looking and acting.) */
		XEvent ev;
		XSync(dpy, False);
		if (XCheckIfEvent(dpy, &ev, is_destroy_of, (XPointer)&c->win))
			how = U_DESTROYED;
	}
	if (how != U_DESTROYED) {
		int rx, ry;
		ungravitate(c, c->gravity, &rx, &ry);
		XSelectInput(dpy, c->win, NoEventMask);
		if (has_shape)
			XShapeSelectInput(dpy, c->win, 0);
		XReparentWindow(dpy, c->win, root, rx, ry);
		XSetWindowBorderWidth(dpy, c->win, c->old_bw);
		if (!fq_is_own(c->win))
			XRemoveFromSaveSet(dpy, c->win);
		XDeleteProperty(dpy, c->win, A(NET_WM_VISIBLE_NAME));
		XDeleteProperty(dpy, c->win, A(NET_FRAME_EXTENTS));
		if (how == U_WITHDRAWN) {
			/* As the ICCCM and EWMH ask: gone, so these go too. */
			set_wm_state(c, WithdrawnState);
			XDeleteProperty(dpy, c->win, A(NET_WM_DESKTOP));
			XDeleteProperty(dpy, c->win, A(NET_WM_STATE));
			XDeleteProperty(dpy, c->win, A(NET_WM_ALLOWED_ACTIONS));
		} else {
			/* Leaving: its state stays for the next window manager to read; it is
			 * mapped, or it would be lost to the next one. */
			XMapWindow(dpy, c->win);
		}
	}
	frame_destroy(c);
	XUngrabServer(dpy);

	XDeleteContext(dpy, c->win, ctx_client);
	if (c->user_time_win && c->user_time_win != c->win) {
		XDeleteContext(dpy, c->user_time_win, ctx_client);
		if (how != U_DESTROYED)
			XSelectInput(dpy, c->user_time_win, NoEventMask);
	}
	for (Client **p = &clients; *p; p = &(*p)->next)
		if (*p == c) {
			*p = c->next;
			break;
		}
	stack_remove(c);
	if (c->has_strut)
		dirty_workarea = true;
	dirty_lists = dirty_stack = true;
	if (c->icon)
		cairo_surface_destroy(c->icon);
	g_free(c->name);
	g_free(c->res_name);
	g_free(c->res_class);
	app_forget(c);
	free(c);
	if (was_active && how != U_EXITING) {
		if (next)
			focus_client(next, last_time);
		else
			focus_client(NULL, last_time);
	}
}

/* Leaving (quitting, restarting, replaced): every window back on the root, mapped,
 * where it was, bottom to top so they stay in order. */
void unmanage_all(void)
{
	Client **order;
	int n = stacking_order(&order);
	Client **copy = malloc(sizeof *copy * (n ? n : 1));
	if (copy) {
		memcpy(copy, order, sizeof *copy * n);
		for (int i = 0; i < n; i++)
			unmanage(copy[i], U_EXITING);
		free(copy);
	}
	while (clients)
		unmanage(clients, U_EXITING);
}

/* ---- Properties changing ---- */

void property_changed(Client *c, Atom a, int state)
{
	(void)state;
	if (a == XA_WM_NAME || a == A(NET_WM_NAME)) {
		/* Read and drawn once the events waiting are handled: a program changing its
		 * title many times a second costs one redraw for each lot. */
		c->name_dirty = true;
		dirty_titles = true;
	} else if (a == XA_WM_NORMAL_HINTS) {
		read_normal_hints(c);
		set_allowed_actions(c);
		frame_redraw(c);
		frame_update_grip(c);
		if (c->max_v || c->max_h || c->snap)
			refit(c);             /* (a tile: its place's lines settled again) */
	} else if (a == XA_WM_HINTS) {
		read_wm_hints(c);
	} else if (a == XA_WM_TRANSIENT_FOR) {
		read_transient(c);
		dirty_stack = true;
	} else if (a == A(WM_PROTOCOLS) || a == A(NET_WM_SYNC_REQUEST_COUNTER)) {
		read_protocols(c);
		frame_client_background(c);
	} else if (a == A(NET_WM_WINDOW_TYPE)) {
		read_type(c);
		update_decoration(c);
		dirty_stack = true;
	} else if (a == A(MOTIF_WM_HINTS)) {
		read_motif(c);
		update_decoration(c);
	} else if (a == A(G4_FRAME_STYLE)) {
		read_frame_style(c);
		c->title_gen++;
		if (c->frame)
			update_decoration(c);       /* (integrated or not: another top edge) */
	} else if (a == A(G4_FRAME_BG)) {
		read_frame_bg(c);
		c->title_gen++;
		frame_redraw(c);
	} else if (a == A(NET_WM_STRUT) || a == A(NET_WM_STRUT_PARTIAL)) {
		read_strut(c);
		dirty_workarea = true;
	} else if (a == A(NET_WM_USER_TIME)) {
		c->user_time_stale = true;          /* (read when wanted: user_time_fresh) */
	} else if (a == A(NET_WM_USER_TIME_WINDOW)) {
		read_user_time(c);
	} else if (a == A(NET_WM_ICON)) {
		if (c->decorated) {
			read_icon(c);
			frame_redraw(c);
		}
	} else if (a == A(GTK_FRAME_EXTENTS)) {
		read_gtk_extents(c);
		if (c->max_v || c->max_h || c->fullscreen)
			refit(c);
		if (wants_decoration(c) != c->decorated)
			update_decoration(c);
	} else if (a == XA_WM_CLASS || a == XInternAtom(dpy, "WM_WINDOW_ROLE", True)) {
		read_class(c);
		app_forget(c);           /* (its program worked out again) */
		apps_note_new();
	} else if (a == A(NET_WM_PID)) {
		read_pid(c);
	}
}

void client_shape_changed(Client *c)
{
	int bs, cs, xb, yb, xc, yc;
	unsigned wb, hb, wc, hc;
	c->shaped = XShapeQueryExtents(dpy, c->win, &bs, &xb, &yb, &wb, &hb, &cs, &xc, &yc, &wc, &hc) && bs;
	frame_shape(c);
}
