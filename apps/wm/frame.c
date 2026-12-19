/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Frames: the title bar and its traffic lights, drawn with cairo and pango; the
 * rounded top corners, cut with the Shape extension so they look right with no
 * compositor; and the grip for resizing from just outside the edges.
 *
 * The title bar is a child window whose background is a pixmap we draw: the X server
 * repaints it by itself whenever any of it is uncovered, so the frame never waits on
 * us to look right, and it never flickers. It is drawn again only when something it
 * shows changes. The frame's own background is the colour of its 1-pixel edge, which
 * is all of it the program's window doesn't cover. */
#include "wm.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <cairo-xlib.h>
#include <pango/pangocairo.h>
#include <X11/extensions/shape.h>

/* The colours: G4 Linux's GTK theme's, Light or Dark (look.c). The traffic lights are
 * the same in both. */
#define C_EDGE_ON      look.edge_on        /* the frame's edge, in front */
#define C_EDGE_OFF     look.edge_off       /* ...and behind */
#define C_BAR_TOP_ON   look.bar_top_on     /* the title bar's shading, top to bottom */
#define C_BAR_LOW_ON   look.bar_low_on
#define C_BAR_OFF      look.bar_off        /* theme_unfocused_bg_color: flat */
#define C_LINE_ON      look.line_on        /* the line under the title bar */
#define C_LINE_OFF     look.line_off       /* unfocused_borders */
#define C_TEXT_ON      look.text_on
#define C_TEXT_OFF     look.text_off       /* insensitive_fg_color */

static const unsigned btn_disc[B_COUNT] = {0xff5f57, 0xfebc2e, 0x28c840};
static const unsigned btn_rim[B_COUNT] = {0xe0443e, 0xdea123, 0x1aab29};
static const unsigned btn_mark[B_COUNT] = {0x680804, 0x854e00, 0x00580c};
#define C_BTN_OFF      look.btn_off        /* behind, or not for use */
#define C_BTN_OFF_RIM  look.btn_off_rim

static PangoFontDescription *title_font;
static cairo_font_options_t *font_opts;
/* One layout for every title, kept: made afresh for each drawing, pango would set up a
 * context and match the font each time (slow on a G4, and titles are drawn often). */
static PangoLayout *title_layout;

void frame_init(void)
{
	title_font = pango_font_description_from_string("Inter Semi-Bold");
	pango_font_description_set_absolute_size(title_font, 13 * PANGO_SCALE);
	font_opts = cairo_font_options_create();
	cairo_font_options_set_antialias(font_opts, CAIRO_ANTIALIAS_GRAY);
	cairo_font_options_set_hint_style(font_opts, CAIRO_HINT_STYLE_SLIGHT);
	cairo_font_options_set_hint_metrics(font_opts, CAIRO_HINT_METRICS_ON);
	PangoContext *ctx = pango_font_map_create_context(pango_cairo_font_map_get_default());
	pango_cairo_context_set_font_options(ctx, font_opts);
	title_layout = pango_layout_new(ctx);
	g_object_unref(ctx);
	pango_layout_set_font_description(title_layout, title_font);
	pango_layout_set_single_paragraph_mode(title_layout, TRUE);
	pango_layout_set_ellipsize(title_layout, PANGO_ELLIPSIZE_END);
}

Extents decor_extents(Client *c)
{
	/* Integrated: no title bar, the program's window up to the top edge */
	return (Extents){BORDER, BORDER, c->frame_style == FS_INTEGRATED ? BORDER : TITLE_H, BORDER};
}

/* The title bar's window: the whole width, or (integrated) only the lights' corner, as tall as the program's
 * top row. */
int title_w(Client *c) { return c->frame_style == FS_INTEGRATED ? MIN(INTEGRATED_W, frame_width(c)) : frame_width(c); }
int title_h(Client *c) { return c->frame_style == FS_INTEGRATED ? BORDER + c->row_h : TITLE_H; }

/* A colour as a pixel of the frame's visual (opaque, if it has alpha). */
static unsigned long pixel(Client *c, unsigned rgb)
{
	Visual *v = c->visual;
	if (v->class == TrueColor || v->class == DirectColor) {
		unsigned long p = 0;
		unsigned long masks[3] = {v->red_mask, v->green_mask, v->blue_mask};
		unsigned comp[3] = {(rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff};
		for (int i = 0; i < 3; i++) {
			unsigned long m = masks[i];
			if (!m)
				continue;
			int shift = 0, bits = 0;
			while (!((m >> shift) & 1))
				shift++;
			while ((m >> (shift + bits)) & 1)
				bits++;
			unsigned long val = bits >= 8 ? (unsigned long)comp[i] << (bits - 8) : comp[i] >> (8 - bits);
			p |= (val << shift) & m;
		}
		if (c->depth == 32)
			p |= ~(v->red_mask | v->green_mask | v->blue_mask) & 0xffffffffUL;
		return p;
	}
	XColor xc = {.red = ((rgb >> 16) & 0xff) * 257, .green = ((rgb >> 8) & 0xff) * 257, .blue = (rgb & 0xff) * 257};
	return XAllocColor(dpy, c->cmap, &xc) ? xc.pixel : BlackPixel(dpy, scr);
}

static void set_source(cairo_t *cr, unsigned rgb)
{
	cairo_set_source_rgb(cr, ((rgb >> 16) & 0xff) / 255.0, ((rgb >> 8) & 0xff) / 255.0, (rgb & 0xff) / 255.0);
}

int frame_width(Client *c) { return c->w + c->ext.l + c->ext.r; }
int frame_height(Client *c) { return c->h + c->ext.t + c->ext.b; }

/* ---- The traffic lights ---- */

static double btn_x(int b) { return BTN_X0 + b * BTN_PITCH; }
static double btn_y(Client *c) { return c->frame_style == FS_INTEGRATED ? BORDER + c->row_h / 2.0 : TITLE_H / 2.0; }

int button_at(Client *c, int x, int y)
{
	if (!c->decorated || c->fullscreen)
		return -1;
	for (int b = 0; b < B_COUNT; b++) {
		double dx = x + 0.5 - btn_x(b), dy = y + 0.5 - btn_y(c);
		if (dx * dx + dy * dy <= (BTN_D / 2.0 + 1.5) * (BTN_D / 2.0 + 1.5))
			return b;
	}
	return -1;
}

/* Over the three lights (and the gaps between): they show their marks. */
bool in_button_group(Client *c, int x, int y)
{
	if (!c->decorated || c->fullscreen)
		return false;
	double y0 = btn_y(c);
	return x >= btn_x(0) - BTN_D / 2 - 4 && x <= btn_x(B_COUNT - 1) + BTN_D / 2 + 4 && y >= y0 - BTN_D / 2 - 5 &&
	       y < y0 + BTN_D / 2 + 5;
}

bool button_enabled(Client *c, int b)
{
	switch (b) {
	case B_CLOSE: return true;
	case B_MIN: return !owner_of(c) && c->type != T_SPLASH;   /* a dialog goes with its window */
	case B_ZOOM: return resizable(c);
	}
	return false;
}

static void draw_button(cairo_t *cr, Client *c, int b)
{
	bool on = button_enabled(c, b) && (c->focused || c->hover);
	unsigned disc = on ? btn_disc[b] : C_BTN_OFF, rim = on ? btn_rim[b] : C_BTN_OFF_RIM;
	double x = btn_x(b), y = btn_y(c), r = BTN_D / 2.0;
	double dim = c->pressed == b && c->pressed_in && on ? 0.8 : 1.0;
	cairo_arc(cr, x, y, r, 0, 2 * M_PI);
	cairo_set_source_rgb(cr, ((rim >> 16) & 0xff) / 255.0 * dim, ((rim >> 8) & 0xff) / 255.0 * dim, (rim & 0xff) / 255.0 * dim);
	cairo_fill(cr);
	cairo_arc(cr, x, y, r - 0.75, 0, 2 * M_PI);
	cairo_set_source_rgb(cr, ((disc >> 16) & 0xff) / 255.0 * dim, ((disc >> 8) & 0xff) / 255.0 * dim, (disc & 0xff) / 255.0 * dim);
	cairo_fill(cr);
	if (!on || !c->hover)
		return;
	/* The marks: x, - and +. */
	set_source(cr, btn_mark[b]);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_width(cr, 1.3);
	if (b == B_CLOSE) {
		double d = 2.4;
		cairo_move_to(cr, x - d, y - d);
		cairo_line_to(cr, x + d, y + d);
		cairo_move_to(cr, x + d, y - d);
		cairo_line_to(cr, x - d, y + d);
	} else if (b == B_MIN) {
		cairo_move_to(cr, x - 3.2, y);
		cairo_line_to(cr, x + 3.2, y);
	} else {
		cairo_move_to(cr, x - 3.1, y);
		cairo_line_to(cr, x + 3.1, y);
		cairo_move_to(cr, x, y - 3.1);
		cairo_line_to(cr, x, y + 3.1);
	}
	cairo_stroke(cr);
}

/* ---- The title bar ---- */

/* The top corners' radius: round, but square while snapped beside others (tiles meet
 * edge to edge, as Split View's do). Zoomed windows keep theirs. */
int frame_radius(Client *c)
{
	return c->snap ? 0 : RADIUS;
}

/* What the title bar shows, in a word, to tell whether it needs drawing again. */
static unsigned title_key(Client *c)
{
	unsigned k = c->focused | (c->hover << 1) | ((c->pressed + 1) << 2) | (c->pressed_in << 5) |
		     ((frame_radius(c) == 0) << 9);
	for (int b = 0; b < B_COUNT; b++)
		k |= button_enabled(c, b) << (6 + b);
	return k ^ (c->title_gen << 10) ^ ((unsigned)c->frame_style << 29) ^ ((unsigned)look.dark << 31);
}

static void paint_title(Client *c, cairo_t *cr, int w)
{
	bool on = c->focused;
	/* The edge colour all over, then the bar inside it, its top corners round. */
	set_source(cr, on ? C_EDGE_ON : C_EDGE_OFF);
	cairo_paint(cr);
	double r = frame_radius(c);
	cairo_new_path(cr);
	if (r > 1) {
		cairo_move_to(cr, 1, TITLE_H);
		cairo_line_to(cr, 1, r);
		cairo_arc(cr, r, r, r - 1, M_PI, 1.5 * M_PI);
		cairo_line_to(cr, w - r, 1);
		cairo_arc(cr, w - r, r, r - 1, 1.5 * M_PI, 2 * M_PI);
		cairo_line_to(cr, w - 1, TITLE_H);
		cairo_close_path(cr);
	} else {
		r = 0;
		cairo_rectangle(cr, 1, 1, w - 2, TITLE_H - 1);
	}
	if (c->frame_style == FS_INTEGRATED) {
		/* Only the lights, on the colour of what the program has under them (its sidebar's, which may be
		 * see-through over frosted glass: the frame then has transparency too), the frame's edge round the
		 * corner as before */
		unsigned long bg = c->frame_bg;
		int h = title_h(c);
		cairo_save(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
		if (bg >> 24)
			cairo_set_source_rgba(cr, ((bg >> 16) & 0xff) / 255.0, ((bg >> 8) & 0xff) / 255.0, (bg & 0xff) / 255.0,
					      (bg >> 24) / 255.0);
		else
			set_source(cr, look.toolbar);
		cairo_new_path(cr);
		cairo_move_to(cr, 1, h);
		if (r > 1) {
			cairo_line_to(cr, 1, r);
			cairo_arc(cr, r, r, r - 1, M_PI, 1.5 * M_PI);
		} else {
			cairo_line_to(cr, 1, 1);
		}
		cairo_line_to(cr, w, 1);
		cairo_line_to(cr, w, h);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_restore(cr);
		for (int b = 0; b < B_COUNT; b++)
			draw_button(cr, c, b);
		return;
	}
	if (c->frame_style != FS_USUAL) {
		/* Flat, in the toolbar's colour (or dark), with no highlight and no line: the bar and the program's
		 * toolbar read as one */
		unsigned bar = c->frame_style == FS_DARK ? look.bar_dark : look.toolbar;
		set_source(cr, bar);
		cairo_fill(cr);
		for (int b = 0; b < B_COUNT; b++)
			draw_button(cr, c, b);
		if (c->frame_style == FS_DARK)
			return;
		goto title;
	}
	if (on) {
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 1, 0, TITLE_H - 1);
		cairo_pattern_add_color_stop_rgb(g, 0, ((C_BAR_TOP_ON >> 16) & 0xff) / 255.0,
						  ((C_BAR_TOP_ON >> 8) & 0xff) / 255.0, (C_BAR_TOP_ON & 0xff) / 255.0);
		cairo_pattern_add_color_stop_rgb(g, 1, ((C_BAR_LOW_ON >> 16) & 0xff) / 255.0,
						  ((C_BAR_LOW_ON >> 8) & 0xff) / 255.0, (C_BAR_LOW_ON & 0xff) / 255.0);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
	} else {
		set_source(cr, C_BAR_OFF);
		cairo_fill(cr);
	}
	/* A highlight along the top, as light catches it (faint in Dark, as the Mac's). */
	cairo_set_source_rgba(cr, 1, 1, 1, on ? look.bar_shine_on : look.bar_shine_off);
	cairo_rectangle(cr, MAX(r, 1), 1, w - 2 * MAX(r, 1), 1);
	cairo_fill(cr);
	/* The line between the title bar and the window. */
	set_source(cr, on ? C_LINE_ON : C_LINE_OFF);
	cairo_rectangle(cr, 1, TITLE_H - 1, w - 2, 1);
	cairo_fill(cr);

	for (int b = 0; b < B_COUNT; b++)
		draw_button(cr, c, b);

title:
	/* The title in the middle, with its program's icon before it; clear of the lights. */
	const char *text = c->name && c->name[0] ? c->name : "";
	PangoLayout *l = title_layout;
	pango_layout_set_text(l, text, -1);
	int icon = c->icon ? 16 + 5 : 0;
	int left = (int)btn_x(B_COUNT - 1) + BTN_D / 2 + 10, right = w - 10;
	int room = right - left - icon;
	if (room < 8)
		return;
	pango_layout_set_width(l, room * PANGO_SCALE);
	PangoRectangle ink, logical;
	pango_layout_get_pixel_extents(l, &ink, &logical);
	int tw = logical.width + icon;
	int x = (w - tw) / 2;
	if (x < left)
		x = left;
	int ty = (TITLE_H - 1 - logical.height) / 2 + 1;
	if (c->icon) {
		cairo_save(cr);
		cairo_set_source_surface(cr, c->icon, x, (TITLE_H - 16) / 2);
		cairo_paint_with_alpha(cr, on ? 1.0 : 0.55);
		cairo_restore(cr);
	}
	set_source(cr, on ? C_TEXT_ON : C_TEXT_OFF);
	cairo_move_to(cr, x + icon - logical.x, ty);
	pango_cairo_show_layout(cr, l);
}

/* Draw the title bar again if what it shows has changed (or its width has). */
void frame_redraw(Client *c)
{
	if (!c->title)
		return;
	int w = title_w(c), h = title_h(c);
	unsigned key = title_key(c) ^ (unsigned)h << 20;
	if (c->title_pm && c->title_pm_w == w && c->title_key == key)
		return;
	Pixmap pm = XCreatePixmap(dpy, c->frame, w, h, c->depth);
	cairo_surface_t *s = cairo_xlib_surface_create(dpy, pm, c->visual, w, h);
	cairo_t *cr = cairo_create(s);
	paint_title(c, cr, w);
	cairo_destroy(cr);
	cairo_surface_flush(s);
	cairo_surface_destroy(s);
	XSetWindowBackgroundPixmap(dpy, c->title, pm);
	XClearWindow(dpy, c->title);
	if (c->title_pm)
		XFreePixmap(dpy, c->title_pm);
	c->title_pm = pm;
	c->title_pm_w = w;
	c->title_key = key;
}

/* ---- The shape: round top corners ---- */

/* How far in row i of a corner of radius r is cut (as Window Maker's macRound cut it,
 * so the compositor's smooth corners fit it). */
static int inset(int r, int i)
{
	return (int)(r - sqrtf((float)(r * r) - (r - i - 0.5f) * (r - i - 0.5f)) + 0.5f);
}

/* Where the pointer reaches it: the whole frame, or (undecorated) as the program's own
 * input shape has it; parked, nowhere (that takes in the program's window inside). */
static void frame_input(Client *c, bool own)
{
	if (c->parked)
		XShapeCombineRectangles(dpy, c->frame, ShapeInput, 0, 0, NULL, 0, ShapeSet, Unsorted);
	else if (own)
		XShapeCombineShape(dpy, c->frame, ShapeInput, c->ext.l, c->ext.t, c->win, ShapeInput, ShapeSet);
	else
		XShapeCombineMask(dpy, c->frame, ShapeInput, 0, 0, None, ShapeSet);
}

void frame_shape(Client *c)
{
	if (!has_shape)
		return;
	int fw = frame_width(c), fh = frame_height(c);
	if (!c->decorated || c->fullscreen) {
		/* As the program shapes its own window, or not at all. */
		if (c->shaped)
			XShapeCombineShape(dpy, c->frame, ShapeBounding, c->ext.l, c->ext.t, c->win, ShapeBounding, ShapeSet);
		else
			XShapeCombineMask(dpy, c->frame, ShapeBounding, 0, 0, None, ShapeSet);
		frame_input(c, true);
		return;
	}
	frame_input(c, false);
	XRectangle rects[RADIUS + 2];
	int R = frame_radius(c);
	int n = 0, r = R && fw >= 4 * R && fh >= 2 * R ? R : 0;
	for (int i = 0; i < r; i++) {
		int in = inset(r, i);
		rects[n++] = (XRectangle){(short)in, (short)i, (unsigned short)(fw - 2 * in), 1};
	}
	int body = c->shaped ? TITLE_H : fh;
	rects[n++] = (XRectangle){0, (short)r, (unsigned short)fw, (unsigned short)MAX(0, body - r)};
	XShapeCombineRectangles(dpy, c->frame, ShapeBounding, 0, 0, rects, n, ShapeSet, YXBanded);
	if (c->shaped)
		XShapeCombineShape(dpy, c->frame, ShapeBounding, c->ext.l, c->ext.t, c->win, ShapeBounding, ShapeUnion);
}

/* ---- Making and unmaking ---- */

void frame_create(Client *c)
{
	XSetWindowAttributes a;
	unsigned long mask = CWEventMask | CWBorderPixel | CWColormap | CWBitGravity;
	memset(&a, 0, sizeof a);
	if (c->depth == 32) {
		/* A program drawing with transparency (a window with see-through shadows, a
		 * terminal): its frame has its visual too, so the compositor sees through it. */
		c->cmap = XCreateColormap(dpy, root, c->visual, AllocNone);
	} else {
		c->visual = DefaultVisual(dpy, scr);
		c->depth = DefaultDepth(dpy, scr);
		c->cmap = DefaultColormap(dpy, scr);
	}
	a.colormap = c->cmap;
	a.border_pixel = 0;
	a.bit_gravity = NorthWestGravity;
	a.event_mask = SubstructureRedirectMask | SubstructureNotifyMask;
	if (c->decorated) {
		a.background_pixel = pixel(c, C_EDGE_OFF);
		mask |= CWBackPixel;
	} else {
		a.background_pixmap = None;
		mask |= CWBackPixmap;
	}
	int fw = frame_width(c), fh = frame_height(c);
	c->frame = XCreateWindow(dpy, root, c->x, c->y, fw, fh, 0, c->depth, InputOutput, c->visual, mask, &a);
	XSaveContext(dpy, c->frame, ctx_client, (XPointer)c);

	/* The grip: invisible, a little larger than the frame, just below it. */
	XSetWindowAttributes g;
	memset(&g, 0, sizeof g);
	g.override_redirect = True;
	g.event_mask = ButtonPressMask | ButtonReleaseMask | PointerMotionMask;
	c->grip = XCreateWindow(dpy, root, c->x - GRIP, c->y - GRIP, fw + 2 * GRIP, fh + 2 * GRIP, 0, 0, InputOnly,
				CopyFromParent, CWOverrideRedirect | CWEventMask, &g);
	XSaveContext(dpy, c->grip, ctx_client, (XPointer)c);
	c->hover = 0;
	c->pressed = -1;
	update_decoration(c);
}

/* The title bar made or taken away, to match c->decorated. */
void frame_decorate(Client *c)
{
	if (c->decorated && !c->fullscreen && !c->title) {
		XSetWindowAttributes a;
		memset(&a, 0, sizeof a);
		a.event_mask = ButtonPressMask | ButtonReleaseMask | PointerMotionMask | EnterWindowMask | LeaveWindowMask;
		a.background_pixmap = None;
		c->title = XCreateWindow(dpy, c->frame, 0, 0, title_w(c), title_h(c), 0, CopyFromParent, InputOutput,
					 CopyFromParent, CWEventMask | CWBackPixmap, &a);
		XSaveContext(dpy, c->title, ctx_client, (XPointer)c);
		c->title_key = ~0u;
		frame_redraw(c);
		XMapWindow(dpy, c->title);
		XSetWindowBackground(dpy, c->frame, pixel(c, c->focused ? C_EDGE_ON : C_EDGE_OFF));
	} else if ((!c->decorated || c->fullscreen) && c->title) {
		XDeleteContext(dpy, c->title, ctx_client);
		XDestroyWindow(dpy, c->title);
		c->title = None;
		if (c->title_pm)
			XFreePixmap(dpy, c->title_pm);
		c->title_pm = None;
		c->title_pm_w = 0;
		XSetWindowBackgroundPixmap(dpy, c->frame, None);
	}
}

void frame_destroy(Client *c)
{
	if (c->title) {
		XDeleteContext(dpy, c->title, ctx_client);
		c->title = None;
	}
	if (c->title_pm)
		XFreePixmap(dpy, c->title_pm);
	c->title_pm = None;
	XDeleteContext(dpy, c->frame, ctx_client);
	XDeleteContext(dpy, c->grip, ctx_client);
	XDestroyWindow(dpy, c->grip);
	XDestroyWindow(dpy, c->frame);
	if (c->cmap && c->cmap != DefaultColormap(dpy, scr))
		XFreeColormap(dpy, c->cmap);
	c->frame = c->grip = None;
}

/* Everything in its place after the size or the frame changed. */
void frame_layout(Client *c)
{
	int fw = frame_width(c), fh = frame_height(c);
	bool ours = c->decorated && !c->fullscreen;
	/* The new picture and shape first: what the new size uncovers shows them at once
	 * (a frame growing under its old shape would show nothing there for a moment). A
	 * program's own shape follows its window, after. */
	if (c->title)
		frame_redraw(c);
	if (ours)
		frame_shape(c);
	XMoveResizeWindow(dpy, c->frame, c->x, c->y, fw, fh);
	XMoveResizeWindow(dpy, c->win, c->ext.l, c->ext.t, c->w, c->h);
	if (c->title) {
		XMoveResizeWindow(dpy, c->title, 0, 0, title_w(c), title_h(c));
		if (c->frame_style == FS_INTEGRATED)
			XRaiseWindow(dpy, c->title);        /* (over the program's window, which reaches the top) */
	}
	XMoveResizeWindow(dpy, c->grip, c->x - GRIP, c->y - GRIP, fw + 2 * GRIP, fh + 2 * GRIP);
	if (!ours)
		frame_shape(c);
}

/* Snapped or not: its corners square or round, and the compositor told. */
void frame_update_corners(Client *c)
{
	if (!c->frame)
		return;
	frame_redraw(c);
	frame_shape(c);
	set_g4_frame(c);
}

/* The program's own window before it has drawn (just shown, or grown): the window's
 * colour, Light or Dark, not what was underneath. GTK leaves its windows' background None,
 * so a new window showed the wallpaper inside its frame for a moment (with a compositor,
 * X fills a new picture from what's below) or the screen as it was (without one) until the
 * program drew. Only GTK's (two sync counters): xterm, Tk and the like clear with a
 * background of their own. Never a see-through (32-bit) window, which a colour would make
 * opaque; only in our frame. */
void frame_client_background(Client *c)
{
	if (c->decorated && !c->fullscreen && c->depth != 32 && c->gtk_counters)
		XSetWindowBackground(dpy, c->win, pixel(c, look.window));
}

/* Light or Dark changed: its edge and title bar drawn again. */
void frame_restyle(Client *c)
{
	frame_client_background(c);
	if (!c->frame || !c->title)
		return;
	XSetWindowBackground(dpy, c->frame, pixel(c, c->focused ? C_EDGE_ON : C_EDGE_OFF));
	XClearWindow(dpy, c->frame);
	c->title_gen++;
	frame_redraw(c);
}

void frame_set_focus_look(Client *c)
{
	if (c->title) {
		XSetWindowBackground(dpy, c->frame, pixel(c, c->focused ? C_EDGE_ON : C_EDGE_OFF));
		XClearWindow(dpy, c->frame);
		frame_redraw(c);
	}
}

/* The grip is there for a window that can be resized by its edges now: one with g4-wm's frame, or one that draws
 * its own (a GTK header bar's: the theme gives it g4-wm's 1-px edge, so this, just outside, is its handle too). */
void frame_update_grip(Client *c)
{
	bool own_frame = c->csd_motif && (c->type == T_NORMAL || c->type == T_DIALOG || c->type == T_UTILITY);
	bool want = c->visible && (c->decorated || own_frame) && resizable(c) && !c->fullscreen && !(c->max_v && c->max_h);
	if (want)
		XMapWindow(dpy, c->grip);
	else
		XUnmapWindow(dpy, c->grip);
}
