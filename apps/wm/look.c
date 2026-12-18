/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Light or Dark, and the accent colour, as G4 Linux's settings choose them.
 *
 * g4-settingsd sets _G4_APPEARANCE on the root window ("dark accent=#0a84ff mode=auto",
 * "light accent=#007aff mode=light"), and only when the look changes: g4-wm reads it as
 * it starts and again when the property changes (no polling), and then draws every
 * frame, and whatever else of its own is showing, again. With no property (no daemon):
 * Light, and Blue.
 *
 * The colours are the GTK theme's (branding/desktop/theme/gtk-3.0, colors-dark.css), as
 * out/appearance/dark-wm-shell.md lists them; the traffic lights are the same in both. */
#include "wm.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLUE_LIGHT 0x007aff
#define BLUE_DARK 0x0a84ff

Look look;

static const Look light = {
	.dark = false,
	.edge_on = 0xa3a3a9, .edge_off = 0xbdbdc2,
	.bar_top_on = 0xf8f8f9, .bar_low_on = 0xe7e7ea, .bar_off = 0xf5f5f7,
	.line_on = 0xc9c9ce, .line_off = 0xdcdce0,
	.text_on = 0x38383b, .text_off = 0xa5a5aa,
	.btn_off = 0xd6d6d8, .btn_off_rim = 0xc4c4c7,
	.bar_shine_on = 0.7, .bar_shine_off = 0.5,
	.toolbar = 0xe9e9eb, .bar_dark = 0x3a3a3c,
	.window = 0xececec, .content = 0xffffff, .text = 0x1d1d1f, .text_secondary = 0x333336,
	.text_disabled = 0xa6a6ab, .list_edge = 0xc3c3c3, .control = 0xffffff, .control_edge = 0xc4c4c6,
	.sheet = 0xf0f0f0, .sheet_edge = 0xb4b4b6, .sheet_dim = 0.08,
	.panel = 0xececed, .panel_alpha = 0.88, .panel_edge_alpha = 0.14, .panel_shine = 0,
	.panel_opaque = 0xe4e4e5, .panel_opaque_edge = 0xc4c4c6, .panel_text = 0x000000,
	.card = 0xf5f5f7, .card_edge = 0xc6c6cb, .card_glyph = 0xd2d2d7, .card_text = 0x1d1d1f,
};

static const Look dark = {
	.dark = true,
	.edge_on = 0x0e0e10, .edge_off = 0x1c1c1e,
	.bar_top_on = 0x3d3d40, .bar_low_on = 0x333336, .bar_off = 0x2b2b2d,
	.line_on = 0x1a1a1c, .line_off = 0x232325,
	.text_on = 0xdfdfe2, .text_off = 0x6c6c70,
	.btn_off = 0x4e4e51, .btn_off_rim = 0x434346,
	.bar_shine_on = 0.12, .bar_shine_off = 0.07,
	.toolbar = 0x353538, .bar_dark = 0x3a3a3c,
	.window = 0x323234, .content = 0x1e1e1f, .text = 0xe5e5e7, .text_secondary = 0xb4b4b9,
	.text_disabled = 0x636366, .list_edge = 0x1e1e20, .control = 0x5a5a5e, .control_edge = 0x1e1e20,
	.sheet = 0x2c2c2e, .sheet_edge = 0x121214, .sheet_dim = 0.25,
	.panel = 0x29292b, .panel_alpha = 0.85, .panel_edge_alpha = 0.5, .panel_shine = 0.12,
	.panel_opaque = 0x2c2c2e, .panel_opaque_edge = 0x121214, .panel_text = 0xffffff,
	.card = 0x2c2c2e, .card_edge = 0x48484b, .card_glyph = 0x5a5a5e, .card_text = 0xe5e5e7,
};

/* ---- Colours ---- */

unsigned mix(unsigned a, unsigned b, double t)
{
	unsigned out = 0;
	for (int s = 16; s >= 0; s -= 8) {
		double v = ((a >> s) & 0xff) * t + ((b >> s) & 0xff) * (1 - t);
		out |= (unsigned)(v + 0.5) << s;
	}
	return out;
}

unsigned shade(unsigned c, double k)
{
	unsigned out = 0;
	for (int s = 16; s >= 0; s -= 8) {
		double v = ((c >> s) & 0xff) * k;
		out |= (unsigned)(v > 255 ? 255 : v + 0.5) << s;
	}
	return out;
}

void rgb(cairo_t *cr, unsigned c)
{
	cairo_set_source_rgb(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0);
}

void rgba(cairo_t *cr, unsigned c, double a)
{
	cairo_set_source_rgba(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0, a);
}

/* A colour as a pixel of the screen's own visual (for a window's background). */
unsigned long screen_pixel(unsigned c)
{
	Visual *v = DefaultVisual(dpy, scr);
	if (v->class == TrueColor && DefaultDepth(dpy, scr) == 24 && v->red_mask == 0xff0000 && v->blue_mask == 0xff)
		return c;
	XColor xc = {.red = ((c >> 16) & 0xff) * 257, .green = ((c >> 8) & 0xff) * 257, .blue = (c & 0xff) * 257};
	return XAllocColor(dpy, DefaultColormap(dpy, scr), &xc) ? xc.pixel : BlackPixel(dpy, scr);
}

/* What follows from the accent. */
static void accents(Look *l)
{
	/* The chosen card: the accent faint over the card (e4f0fe for blue, in Light). */
	l->card_lit = l->dark ? mix(l->accent, 0x1e1e1e, 0.22) : mix(l->accent, 0xffffff, 0.11);
	/* The snap preview's edge: the accent mixed 40% with white. */
	l->accent_light = mix(l->accent, 0xffffff, 0.6);
}

/* ---- Reading it ---- */

static unsigned parse_hex(const char *s, unsigned fallback)
{
	if (*s == '#')
		s++;
	char *end;
	unsigned long v = strtoul(s, &end, 16);
	return end - s == 6 ? (unsigned)v : fallback;
}

/* "dark accent=#0a84ff mode=auto": the look it says. */
static Look parse(const char *s)
{
	bool is_dark = false;
	unsigned accent = 0;
	bool have_accent = false;
	char word[64];
	while (s && *s) {
		while (*s && isspace((unsigned char)*s))
			s++;
		size_t n = 0;
		while (s[n] && !isspace((unsigned char)s[n]))
			n++;
		if (!n)
			break;
		snprintf(word, sizeof word, "%.*s", (int)(n < sizeof word ? n : sizeof word - 1), s);
		s += n;
		if (!strcmp(word, "dark"))
			is_dark = true;
		else if (!strcmp(word, "light"))
			is_dark = false;
		else if (!strncmp(word, "accent=", 7)) {
			unsigned v = parse_hex(word + 7, 0x1000000);   /* (not six hex digits: no accent) */
			if (v <= 0xffffff) {
				accent = v;
				have_accent = true;
			}
		}
	}
	Look l = is_dark ? dark : light;
	l.accent = have_accent ? accent : is_dark ? BLUE_DARK : BLUE_LIGHT;
	accents(&l);
	return l;
}

static char *read_property(void)
{
	Atom type;
	int format;
	unsigned long n, left;
	unsigned char *data = NULL;
	char *s = NULL;
	if (XGetWindowProperty(dpy, root, A(G4_APPEARANCE), 0, 256, False, AnyPropertyType, &type, &format, &n, &left,
			       &data) == Success && data && format == 8)
		s = strndup((char *)data, n);
	if (data)
		XFree(data);
	return s;
}

void look_init(void)
{
	char *s = read_property();
	look = parse(s);
	debug("look: %s, accent #%06x%s", look.dark ? "Dark" : "Light", look.accent, s ? "" : " (no _G4_APPEARANCE)");
	free(s);
}

/* _G4_APPEARANCE changed: if the look did, everything of ours drawn again. */
void look_changed(void)
{
	char *s = read_property();
	Look l = parse(s);
	free(s);
	if (l.dark == look.dark && l.accent == look.accent)
		return;
	look = l;
	say("look: %s, accent #%06x", look.dark ? "Dark" : "Light", look.accent);
	for (Client *c = clients; c; c = c->next)
		frame_restyle(c);
	switcher_restyle();
	fq_restyle();
	assist_restyle();
	snap_restyle();
}
