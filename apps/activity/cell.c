/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The table's cells, drawn cheaply.
 *
 * GTK's own text cell lays its text out afresh each time it is drawn: shaping it with
 * HarfBuzz, through GObject's property machinery, for every cell of every row on show.
 * The table is drawn again after each sample (rows move as they re-sort), so on a G4 that
 * was most of what Activity Monitor cost. This cell keeps each text it has laid out
 * ("0.0", "dylandavies", a process's name), and draws a row's stripe and icon itself.
 * What it draws is handed to it directly by the column's data function. */
#include "activity.h"

#include <string.h>

struct _ActCell {
	GtkCellRenderer parent;
	char text[256];             /* this row's, set just before it is drawn */
	GdkPixbuf *icon;            /* the same (not owned); with_icon: the name column */
	gboolean odd, with_icon, ellipsize;
	double xalign;
	int height;                 /* a row's, from the font: 0 until known */
	GdkRGBA alt, ink;           /* the theme's row stripe and text colours */
	gboolean have_colours;
	GHashTable *layouts;        /* text -> PangoLayout, laid out */
	GHashTable *surfaces;       /* GdkPixbuf -> cairo_surface_t */
};

G_DEFINE_TYPE(ActCell, act_cell, GTK_TYPE_CELL_RENDERER)

#define PAD 6
#define ICON_SLOT 26

static void forget(ActCell *c)
{
	g_hash_table_remove_all(c->layouts);
	g_hash_table_remove_all(c->surfaces);
	c->height = 0;
	c->have_colours = FALSE;
}

static PangoLayout *layout_for(ActCell *c, GtkWidget *w, int width)
{
	PangoLayout *l = g_hash_table_lookup(c->layouts, c->text);
	if (!l) {
		/* Numbers come and go (CPU times grow): a full cache starts again. */
		if (g_hash_table_size(c->layouts) > 1500)
			g_hash_table_remove_all(c->layouts);
		l = gtk_widget_create_pango_layout(w, c->text);
		if (c->ellipsize)
			pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
		g_hash_table_insert(c->layouts, g_strdup(c->text), l);
	}
	if (c->ellipsize && pango_layout_get_width(l) != width * PANGO_SCALE)
		pango_layout_set_width(l, MAX(1, width) * PANGO_SCALE);
	return l;
}

static void render(GtkCellRenderer *r, cairo_t *cr, GtkWidget *w, const GdkRectangle *bg,
		   const GdkRectangle *area, GtkCellRendererState flags)
{
	ActCell *c = ACT_CELL(r);
	gboolean sel = (flags & GTK_CELL_RENDERER_SELECTED) != 0;
	/* Every other row, and the words, in the theme's colours: looked up once (and again
	 * when the theme changes), not for every cell of every frame. */
	if (!c->have_colours) {
		GtkStyleContext *sc = gtk_widget_get_style_context(w);
		c->alt = (GdkRGBA){.957, .961, .961, 1};
		c->ink = (GdkRGBA){.114, .114, .122, 1};
		gtk_style_context_lookup_color(sc, "g4_row_alt", &c->alt);
		gtk_style_context_lookup_color(sc, "g4_text", &c->ink);
		c->have_colours = TRUE;
	}
	GdkRGBA alt = c->alt, ink = c->ink;
	if (c->odd && !sel) {
		gdk_cairo_set_source_rgba(cr, &alt);
		cairo_rectangle(cr, bg->x, bg->y, bg->width, bg->height);
		cairo_fill(cr);
	}
	int x = area->x + PAD, avail = area->width - 2 * PAD;
	if (c->with_icon) {
		if (c->icon) {
			cairo_surface_t *s = g_hash_table_lookup(c->surfaces, c->icon);
			if (!s) {
				s = gdk_cairo_surface_create_from_pixbuf(c->icon, 1, NULL);
				g_hash_table_insert(c->surfaces, g_object_ref(c->icon), s);
			}
			int ih = gdk_pixbuf_get_height(c->icon);
			cairo_set_source_surface(cr, s, x, area->y + (area->height - ih) / 2);
			cairo_paint(cr);
		}
		x += ICON_SLOT;
		avail -= ICON_SLOT;
	}
	if (!c->text[0])
		return;
	PangoLayout *l = layout_for(c, w, avail);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	double tx = c->xalign > .5 ? area->x + area->width - PAD - lw : x;
	if (sel)
		cairo_set_source_rgb(cr, 1, 1, 1);
	else
		gdk_cairo_set_source_rgba(cr, &ink);
	cairo_move_to(cr, tx, area->y + (area->height - lh) / 2);
	pango_cairo_show_layout(cr, l);
}

static void preferred_width(GtkCellRenderer *r, GtkWidget *w, int *min, int *nat)
{
	(void)r;
	(void)w;
	/* (Either may be NULL: GTK sometimes asks for one alone.) */
	if (min)
		*min = 2 * PAD;
	if (nat)
		*nat = 2 * PAD;
}

static void preferred_height(GtkCellRenderer *r, GtkWidget *w, int *min, int *nat)
{
	ActCell *c = ACT_CELL(r);
	if (!c->height) {
		PangoLayout *l = gtk_widget_create_pango_layout(w, "Ag");
		int lh;
		pango_layout_get_pixel_size(l, NULL, &lh);
		g_object_unref(l);
		c->height = MAX(lh + 2, 18);
	}
	if (min)
		*min = c->height;
	if (nat)
		*nat = c->height;
}

static void finalize(GObject *o)
{
	ActCell *c = ACT_CELL(o);
	g_hash_table_unref(c->layouts);
	g_hash_table_unref(c->surfaces);
	G_OBJECT_CLASS(act_cell_parent_class)->finalize(o);
}

static void act_cell_class_init(ActCellClass *k)
{
	GtkCellRendererClass *rk = GTK_CELL_RENDERER_CLASS(k);
	rk->render = render;
	rk->get_preferred_width = preferred_width;
	rk->get_preferred_height = preferred_height;
	G_OBJECT_CLASS(k)->finalize = finalize;
}

static void act_cell_init(ActCell *c)
{
	c->layouts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
	c->surfaces = g_hash_table_new_full(NULL, NULL, g_object_unref, (GDestroyNotify)cairo_surface_destroy);
}

static void on_style(GtkWidget *w, gpointer data)
{
	(void)w;
	forget(data);
}

GtkCellRenderer *act_cell_new(GtkWidget *tree, double xalign, gboolean with_icon, gboolean ellipsize)
{
	ActCell *c = g_object_new(ACT_TYPE_CELL, NULL);
	c->xalign = xalign;
	c->with_icon = with_icon;
	c->ellipsize = ellipsize;
	/* A new font or theme: lay everything out again. */
	g_signal_connect_object(tree, "style-updated", G_CALLBACK(on_style), c, 0);
	return GTK_CELL_RENDERER(c);
}

void act_cell_set(GtkCellRenderer *r, const char *text, GdkPixbuf *icon, gboolean odd)
{
	ActCell *c = ACT_CELL(r);
	g_strlcpy(c->text, text ? text : "", sizeof c->text);
	c->icon = icon;
	c->odd = odd;
}
