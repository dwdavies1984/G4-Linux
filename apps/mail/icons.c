/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Mail's pictures, G4 Linux's own: thin line drawings in the manner of Mac OS X 10.15's
 * toolbar and sidebar, drawn with cairo at whatever size they're wanted, in the colour
 * of the text around them (so they're right in light and dark, dimmed when disabled
 * and white on a selected row). Preferences' tabs get bigger ones in colour. */
#include "mail.h"
#include <math.h>

/* Everything is drawn in a 1x1 box; lw is the line's width in pixels. */
static void begin(cairo_t *cr, double x, double y, double s, double lw)
{
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, s, s);
	cairo_set_line_width(cr, lw / s);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
}

static void rrect(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
	cairo_close_path(cr);
}

static void line(cairo_t *cr, double x1, double y1, double x2, double y2)
{
	cairo_move_to(cr, x1, y1);
	cairo_line_to(cr, x2, y2);
}

static void envelope(cairo_t *cr)
{
	rrect(cr, .1, .24, .8, .54, .05);
	cairo_move_to(cr, .12, .28);
	cairo_line_to(cr, .5, .56);
	cairo_line_to(cr, .88, .28);
	cairo_stroke(cr);
}

static void tray(cairo_t *cr, double top)
{
	/* an in-tray: a shallow box with a dip in its front */
	cairo_move_to(cr, .12, .58);
	cairo_line_to(cr, .2, top);
	cairo_line_to(cr, .8, top);
	cairo_line_to(cr, .88, .58);
	cairo_line_to(cr, .88, .8);
	cairo_line_to(cr, .12, .8);
	cairo_close_path(cr);
	cairo_move_to(cr, .12, .58);
	cairo_line_to(cr, .36, .58);
	cairo_curve_to(cr, .38, .68, .62, .68, .64, .58);
	cairo_line_to(cr, .88, .58);
	cairo_stroke(cr);
}

static void plane(cairo_t *cr)
{
	cairo_move_to(cr, .1, .48);
	cairo_line_to(cr, .9, .14);
	cairo_line_to(cr, .62, .86);
	cairo_line_to(cr, .46, .56);
	cairo_close_path(cr);
	line(cr, .46, .56, .9, .14);
	cairo_stroke(cr);
}

static void arrow_left(cairo_t *cr, double dx)
{
	cairo_move_to(cr, .42 + dx, .26);
	cairo_line_to(cr, .2 + dx, .46);
	cairo_line_to(cr, .42 + dx, .66);
	cairo_stroke(cr);
}

static void bin(cairo_t *cr)
{
	line(cr, .16, .26, .84, .26);
	cairo_move_to(cr, .38, .26);
	cairo_line_to(cr, .4, .16);
	cairo_line_to(cr, .6, .16);
	cairo_line_to(cr, .62, .26);
	cairo_move_to(cr, .24, .26);
	cairo_line_to(cr, .29, .86);
	cairo_line_to(cr, .71, .86);
	cairo_line_to(cr, .76, .26);
	line(cr, .42, .38, .43, .74);
	line(cr, .58, .38, .57, .74);
	cairo_stroke(cr);
}

static void box(cairo_t *cr)
{
	rrect(cr, .12, .2, .76, .17, .03);
	cairo_move_to(cr, .18, .37);
	cairo_line_to(cr, .18, .82);
	cairo_line_to(cr, .82, .82);
	cairo_line_to(cr, .82, .37);
	line(cr, .4, .5, .6, .5);
	cairo_stroke(cr);
}

static void flag(cairo_t *cr, gboolean fill)
{
	line(cr, .24, .12, .24, .9);
	cairo_stroke(cr);
	cairo_move_to(cr, .24, .16);
	cairo_curve_to(cr, .42, .08, .56, .26, .78, .16);
	cairo_line_to(cr, .78, .52);
	cairo_curve_to(cr, .56, .62, .42, .44, .24, .52);
	cairo_close_path(cr);
	if (fill)
		cairo_fill_preserve(cr);
	cairo_stroke(cr);
}

static void folder(cairo_t *cr)
{
	cairo_move_to(cr, .1, .26);
	cairo_line_to(cr, .38, .26);
	cairo_line_to(cr, .45, .34);
	cairo_line_to(cr, .9, .34);
	cairo_line_to(cr, .9, .8);
	cairo_line_to(cr, .1, .8);
	cairo_close_path(cr);
	line(cr, .1, .42, .9, .42);
	cairo_stroke(cr);
}

void icon_draw(cairo_t *cr, IconId id, double x, double y, double s, const GdkRGBA *c)
{
	gdk_cairo_set_source_rgba(cr, c);
	begin(cr, x, y, s, MAX(1.05, s / 15.0));
	switch (id) {
	case IC_GET_MAIL:
		envelope(cr);
		break;
	case IC_COMPOSE:
		cairo_move_to(cr, .56, .2);
		cairo_line_to(cr, .2, .2);
		cairo_line_to(cr, .2, .82);
		cairo_line_to(cr, .8, .82);
		cairo_line_to(cr, .8, .46);
		cairo_stroke(cr);
		cairo_move_to(cr, .44, .6);
		cairo_line_to(cr, .47, .5);
		cairo_line_to(cr, .82, .14);
		cairo_line_to(cr, .9, .22);
		cairo_line_to(cr, .55, .58);
		cairo_close_path(cr);
		cairo_stroke(cr);
		break;
	case IC_ARCHIVE:
		box(cr);
		break;
	case IC_TRASH:
		bin(cr);
		break;
	case IC_JUNK:
		box(cr);
		line(cr, .4, .56, .6, .74);
		line(cr, .6, .56, .4, .74);
		cairo_stroke(cr);
		break;
	case IC_REPLY:
		arrow_left(cr, 0);
		cairo_move_to(cr, .2, .46);
		cairo_line_to(cr, .58, .46);
		cairo_curve_to(cr, .8, .46, .86, .6, .86, .78);
		cairo_stroke(cr);
		break;
	case IC_REPLY_ALL:
		arrow_left(cr, .1);
		arrow_left(cr, -.08);
		cairo_move_to(cr, .3, .46);
		cairo_line_to(cr, .62, .46);
		cairo_curve_to(cr, .82, .46, .88, .6, .88, .78);
		cairo_stroke(cr);
		break;
	case IC_FORWARD:
		line(cr, .14, .5, .84, .5);
		cairo_move_to(cr, .58, .26);
		cairo_line_to(cr, .84, .5);
		cairo_line_to(cr, .58, .74);
		cairo_stroke(cr);
		break;
	case IC_FLAG:
		flag(cr, FALSE);
		break;
	case IC_MOVE:
		tray(cr, .44);
		line(cr, .5, .1, .5, .5);
		cairo_move_to(cr, .38, .38);
		cairo_line_to(cr, .5, .5);
		cairo_line_to(cr, .62, .38);
		cairo_stroke(cr);
		break;
	case IC_SIDEBAR:
		rrect(cr, .1, .2, .8, .6, .06);
		line(cr, .38, .2, .38, .8);
		cairo_stroke(cr);
		line(cr, .17, .32, .3, .32);
		line(cr, .17, .42, .3, .42);
		line(cr, .17, .52, .3, .52);
		cairo_stroke(cr);
		break;
	case IC_FILTER:
		cairo_arc(cr, .5, .5, .38, 0, 2 * M_PI);
		cairo_stroke(cr);
		line(cr, .3, .38, .7, .38);
		line(cr, .36, .5, .64, .5);
		line(cr, .43, .62, .57, .62);
		cairo_stroke(cr);
		break;
	case IC_SEND:
	case IC_SENT:
		plane(cr);
		break;
	case IC_ATTACH:
		cairo_move_to(cr, .66, .34);
		cairo_line_to(cr, .38, .66);
		cairo_curve_to(cr, .3, .76, .44, .86, .52, .76);
		cairo_line_to(cr, .8, .42);
		cairo_curve_to(cr, .94, .26, .72, .04, .58, .2);
		cairo_line_to(cr, .26, .58);
		cairo_curve_to(cr, .06, .82, .4, 1.0, .6, .8);
		cairo_line_to(cr, .78, .6);
		cairo_stroke(cr);
		break;
	case IC_INBOX:
		tray(cr, .26);
		break;
	case IC_ALL:
		tray(cr, .36);
		line(cr, .26, .24, .74, .24);
		line(cr, .32, .14, .68, .14);
		cairo_stroke(cr);
		break;
	case IC_DRAFTS:
		cairo_move_to(cr, .24, .1);
		cairo_line_to(cr, .58, .1);
		cairo_line_to(cr, .78, .3);
		cairo_line_to(cr, .78, .9);
		cairo_line_to(cr, .24, .9);
		cairo_close_path(cr);
		cairo_move_to(cr, .58, .1);
		cairo_line_to(cr, .58, .3);
		cairo_line_to(cr, .78, .3);
		cairo_stroke(cr);
		line(cr, .34, .48, .68, .48);
		line(cr, .34, .6, .68, .6);
		line(cr, .34, .72, .56, .72);
		cairo_stroke(cr);
		break;
	case IC_FOLDER:
		folder(cr);
		break;
	case IC_CHEVRON:
		cairo_move_to(cr, .2, .36);
		cairo_line_to(cr, .5, .66);
		cairo_line_to(cr, .8, .36);
		cairo_stroke(cr);
		break;
	case IC_GEAR: {
		for (int i = 0; i < 8; i++) {
			double a = i * M_PI / 4;
			line(cr, .5 + .26 * cos(a), .5 + .26 * sin(a), .5 + .4 * cos(a), .5 + .4 * sin(a));
		}
		cairo_stroke(cr);
		cairo_arc(cr, .5, .5, .26, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_arc(cr, .5, .5, .1, 0, 2 * M_PI);
		cairo_stroke(cr);
		break;
	}
	case IC_WARNING:
		cairo_move_to(cr, .5, .12);
		cairo_line_to(cr, .9, .84);
		cairo_line_to(cr, .1, .84);
		cairo_close_path(cr);
		cairo_stroke(cr);
		line(cr, .5, .38, .5, .6);
		cairo_stroke(cr);
		cairo_arc(cr, .5, .72, .035, 0, 2 * M_PI);
		cairo_fill(cr);
		break;
	case IC_REPLIED:
		arrow_left(cr, 0);
		cairo_move_to(cr, .2, .46);
		cairo_line_to(cr, .56, .46);
		cairo_curve_to(cr, .76, .46, .82, .58, .82, .74);
		cairo_stroke(cr);
		break;
	case IC_FORWARDED:
		line(cr, .18, .5, .8, .5);
		cairo_move_to(cr, .56, .28);
		cairo_line_to(cr, .8, .5);
		cairo_line_to(cr, .56, .72);
		cairo_stroke(cr);
		break;
	case IC_SEARCH:
		cairo_arc(cr, .43, .43, .26, 0, 2 * M_PI);
		line(cr, .62, .62, .86, .86);
		cairo_stroke(cr);
		break;
	case IC_LOCK:
		rrect(cr, .22, .44, .56, .44, .06);
		cairo_stroke(cr);
		cairo_arc_negative(cr, .5, .44, .18, 0, M_PI);
		cairo_stroke(cr);
		break;
	case IC_HEADER:
		line(cr, .2, .3, .8, .3);
		line(cr, .2, .5, .8, .5);
		line(cr, .2, .7, .6, .7);
		cairo_stroke(cr);
		break;
	case IC_EMOJI:
		cairo_arc(cr, .5, .5, .38, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_arc(cr, .37, .42, .045, 0, 2 * M_PI);
		cairo_arc(cr, .63, .42, .045, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_arc(cr, .5, .52, .2, .15 * M_PI, .85 * M_PI);
		cairo_stroke(cr);
		break;
	case IC_PHOTO:
		rrect(cr, .12, .22, .76, .58, .06);
		cairo_stroke(cr);
		cairo_move_to(cr, .2, .72);
		cairo_line_to(cr, .42, .46);
		cairo_line_to(cr, .56, .6);
		cairo_line_to(cr, .66, .5);
		cairo_line_to(cr, .8, .72);
		cairo_stroke(cr);
		cairo_arc(cr, .66, .36, .06, 0, 2 * M_PI);
		cairo_fill(cr);
		break;
	default:
		break;
	}
	cairo_restore(cr);
}

IconId role_icon(int role)
{
	switch (role) {
	case ROLE_INBOX: return IC_INBOX;
	case ROLE_DRAFTS: return IC_DRAFTS;
	case ROLE_SENT: return IC_SENT;
	case ROLE_JUNK: return IC_JUNK;
	case ROLE_TRASH: return IC_TRASH;
	case ROLE_ARCHIVE: return IC_ARCHIVE;
	case ROLE_ALL: return IC_ALL;
	case ROLE_FLAGGED: return IC_FLAG;
	default: return IC_FOLDER;
	}
}

/* ---- As widgets ---- */

static gboolean on_icon_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	IconId id = GPOINTER_TO_INT(u);
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	GdkRGBA c;
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &c);
	int wd = gtk_widget_get_allocated_width(w), ht = gtk_widget_get_allocated_height(w);
	double s = MIN(wd, ht);
	icon_draw(cr, id, (wd - s) / 2, (ht - s) / 2, s, &c);
	return FALSE;
}

GtkWidget *icon_widget(IconId id, int size)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size, size);
	gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
	gtk_widget_set_halign(d, GTK_ALIGN_CENTER);
	g_signal_connect(d, "draw", G_CALLBACK(on_icon_draw), GINT_TO_POINTER(id));
	return d;
}

GtkWidget *icon_button(IconId id, const char *tip)
{
	GtkWidget *b = gtk_button_new();
	gtk_container_add(GTK_CONTAINER(b), icon_widget(id, 18));
	if (tip)
		gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_can_focus(b, FALSE);
	return b;
}

/* Preferences' tabs: bigger pictures in colour, like the Mac's. */
static gboolean on_color_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	IconId id = GPOINTER_TO_INT(u);
	int wd = gtk_widget_get_allocated_width(w), ht = gtk_widget_get_allocated_height(w);
	double s = MIN(wd, ht);
	cairo_translate(cr, (wd - s) / 2, (ht - s) / 2);
	GdkRGBA white = {1, 1, 1, 1}, grey = {.42, .42, .45, 1}, ink = {.2, .24, .32, 1};
	if (dark)
		ink = (GdkRGBA){.86, .87, .9, 1};
	switch (id) {
	case IC_GENERAL: {
		/* a switch */
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, s);
		cairo_pattern_add_color_stop_rgb(g, 0, .97, .97, .98);
		cairo_pattern_add_color_stop_rgb(g, 1, .85, .85, .87);
		rrect(cr, s * .26, s * .1, s * .48, s * .8, s * .08);
		cairo_set_source(cr, g);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .25);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		cairo_pattern_destroy(g);
		rrect(cr, s * .4, s * .22, s * .2, s * .32, s * .04);
		cairo_set_source_rgb(cr, .55, .55, .58);
		cairo_fill(cr);
		break;
	}
	case IC_ACCOUNTS: {
		/* @ on a blue disc */
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, s);
		cairo_pattern_add_color_stop_rgb(g, 0, .32, .66, 1);
		cairo_pattern_add_color_stop_rgb(g, 1, .06, .43, .92);
		cairo_arc(cr, s / 2, s / 2, s * .44, 0, 2 * M_PI);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_set_line_width(cr, s * .07);
		cairo_arc(cr, s / 2, s / 2, s * .12, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_arc(cr, s / 2, s / 2, s * .26, -.2, 1.9 * M_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, s * .62, s * .38);
		cairo_line_to(cr, s * .62, s * .56);
		cairo_curve_to(cr, s * .62, s * .66, s * .76, s * .66, s * .76, s * .5);
		cairo_stroke(cr);
		break;
	}
	case IC_VIEWING:
		/* reading glasses */
		cairo_set_source_rgb(cr, ink.red, ink.green, ink.blue);
		cairo_set_line_width(cr, s * .06);
		cairo_arc(cr, s * .3, s * .58, s * .16, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_arc(cr, s * .7, s * .58, s * .16, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, s * .46, s * .56);
		cairo_curve_to(cr, s * .48, s * .5, s * .52, s * .5, s * .54, s * .56);
		cairo_stroke(cr);
		cairo_move_to(cr, s * .14, s * .56);
		cairo_line_to(cr, s * .08, s * .36);
		cairo_move_to(cr, s * .86, s * .56);
		cairo_line_to(cr, s * .92, s * .36);
		cairo_stroke(cr);
		break;
	case IC_COMPOSING:
		/* a sheet and a pencil */
		cairo_set_source_rgb(cr, 1, 1, 1);
		rrect(cr, s * .14, s * .14, s * .58, s * .72, s * .03);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .3);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .25);
		for (int i = 0; i < 4; i++) {
			cairo_move_to(cr, s * .22, s * (.3 + i * .12));
			cairo_line_to(cr, s * .6, s * (.3 + i * .12));
		}
		cairo_stroke(cr);
		cairo_save(cr);
		cairo_translate(cr, s * .62, s * .5);
		cairo_rotate(cr, -.8);
		cairo_set_source_rgb(cr, .98, .75, .18);
		cairo_rectangle(cr, -s * .06, -s * .4, s * .12, s * .58);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, .93, .78, .6);
		cairo_move_to(cr, -s * .06, s * .18);
		cairo_line_to(cr, s * .06, s * .18);
		cairo_line_to(cr, 0, s * .3);
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, .95, .45, .5);
		cairo_rectangle(cr, -s * .06, -s * .46, s * .12, s * .08);
		cairo_fill(cr);
		cairo_restore(cr);
		break;
	case IC_SIGNATURE:
		/* a signature's flourish */
		cairo_set_source_rgb(cr, ink.red, ink.green, ink.blue);
		cairo_set_line_width(cr, s * .045);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_move_to(cr, s * .1, s * .62);
		cairo_curve_to(cr, s * .2, s * .2, s * .32, s * .2, s * .3, s * .5);
		cairo_curve_to(cr, s * .28, s * .8, s * .4, s * .7, s * .46, s * .5);
		cairo_curve_to(cr, s * .5, s * .38, s * .54, s * .62, s * .6, s * .56);
		cairo_curve_to(cr, s * .66, s * .5, s * .7, s * .6, s * .76, s * .54);
		cairo_curve_to(cr, s * .82, s * .48, s * .86, s * .56, s * .92, s * .5);
		cairo_stroke(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .3);
		cairo_set_line_width(cr, 1);
		cairo_move_to(cr, s * .1, s * .78);
		cairo_line_to(cr, s * .9, s * .78);
		cairo_stroke(cr);
		break;
	default:
		icon_draw(cr, id, 0, 0, s, &grey);
		(void)white;
	}
	return FALSE;
}

GtkWidget *color_icon_widget(IconId id, int size)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size, size);
	gtk_widget_set_halign(d, GTK_ALIGN_CENTER);
	g_signal_connect(d, "draw", G_CALLBACK(on_color_draw), GINT_TO_POINTER(id));
	return d;
}
