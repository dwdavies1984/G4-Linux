/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The list's Date Modified, Size and Kind cells: GtkCellRendererText, drawn from a
 * cache of finished layouts.
 *
 * GtkCellRendererText makes a new PangoLayout on every draw of every cell, shapes the
 * text whole to measure it, then shapes it again cut to the cell's width. A list draws
 * the same few strings over and over ("Today, 9:24 AM", "PNG image", "12 KB"): on the
 * G4, shaping was most of what a scroll step cost the program. Here a cell's finished
 * layout and where it goes are kept, by its text and the cell's size; a cell is drawn
 * exactly as GtkCellRendererText draws it (the same widths, offsets, clip and
 * gtk_render_layout), and anything unusual (right to left, prelit) is left to it. */
#include "files.h"

typedef struct {
	GtkCellRendererText parent;
	const char *text;        /* set just before each draw, by the column's data function */
	GHashTable *cache;       /* "w h xalign xpad ypad text" -> Cached */
	PangoContext *context;   /* the cache is for this context, at this serial */
	guint serial;
} G4CachedText;

typedef struct {
	GtkCellRendererTextClass parent;
} G4CachedTextClass;

typedef struct {
	PangoLayout *layout;
	int dx, dy;              /* from the cell's corner to where the layout is drawn */
} Cached;

G_DEFINE_TYPE(G4CachedText, g4_cached_text, GTK_TYPE_CELL_RENDERER_TEXT)

static void cached_free(gpointer p)
{
	Cached *c = p;
	g_object_unref(c->layout);
	g_free(c);
}

/* As GtkCellRendererText's get_layout, get_size and render work it out (3.24): the text
 * measured whole, the x offset from that, then the layout cut to what's left. */
static Cached *make(G4CachedText *t, GtkWidget *widget, const GdkRectangle *area, float xalign, float yalign, int xpad, int ypad)
{
	PangoLayout *layout = gtk_widget_create_pango_layout(widget, t->text);
	PangoAttrList *attrs = pango_attr_list_new();
	PangoRectangle rect;
	Cached *c = g_new(Cached, 1);
	pango_layout_set_single_paragraph_mode(layout, FALSE);
	pango_attr_list_insert(attrs, pango_attr_font_desc_new(pango_font_description_new()));
	pango_layout_set_attributes(layout, attrs);
	pango_attr_list_unref(attrs);
	pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
	pango_layout_set_width(layout, -1);
	pango_layout_set_wrap(layout, PANGO_WRAP_CHAR);
	pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
	pango_layout_get_pixel_extents(layout, NULL, &rect);
	rect.height = MIN(rect.height, area->height - 2 * ypad);
	rect.width = MIN(rect.width, area->width - 2 * xpad);
	int x = MAX((int)(xalign * (area->width - (rect.width + 2 * xpad))), 0);
	int y = MAX((int)(yalign * (area->height - (rect.height + 2 * ypad))), 0);
	pango_layout_set_width(layout, (area->width - x - 2 * xpad) * PANGO_SCALE);
	pango_layout_get_pixel_extents(layout, NULL, &rect);
	c->layout = layout;
	c->dx = x - rect.x + xpad;
	c->dy = y + ypad;
	return c;
}

static void render(GtkCellRenderer *cell, cairo_t *cr, GtkWidget *widget, const GdkRectangle *background,
		   const GdkRectangle *area, GtkCellRendererState flags)
{
	G4CachedText *t = (G4CachedText *)cell;
	if ((flags & GTK_CELL_RENDERER_PRELIT) || gtk_widget_get_direction(widget) == GTK_TEXT_DIR_RTL) {
		g_object_set(cell, "text", t->text, NULL);
		GTK_CELL_RENDERER_CLASS(g4_cached_text_parent_class)->render(cell, cr, widget, background, area, flags);
		return;
	}
	if (!t->text || !*t->text)
		return;
	PangoContext *pc = gtk_widget_get_pango_context(widget);
	if (pc != t->context || pango_context_get_serial(pc) != t->serial || g_hash_table_size(t->cache) > 1024) {
		g_hash_table_remove_all(t->cache);
		t->context = pc;
		t->serial = pango_context_get_serial(pc);
	}
	float xalign, yalign;
	int xpad, ypad;
	gtk_cell_renderer_get_alignment(cell, &xalign, &yalign);
	gtk_cell_renderer_get_padding(cell, &xpad, &ypad);
	char *key = g_strdup_printf("%d %d %g %g %d %d %s", area->width, area->height, xalign, yalign, xpad, ypad, t->text);
	Cached *c = g_hash_table_lookup(t->cache, key);
	if (!c) {
		c = make(t, widget, area, xalign, yalign, xpad, ypad);
		g_hash_table_insert(t->cache, key, c);
	} else
		g_free(key);
	cairo_save(cr);
	gdk_cairo_rectangle(cr, area);
	cairo_clip(cr);
	gtk_render_layout(gtk_widget_get_style_context(widget), cr, area->x + c->dx, area->y + c->dy, c->layout);
	cairo_restore(cr);
}

static void finalize(GObject *o)
{
	g_hash_table_destroy(((G4CachedText *)o)->cache);
	G_OBJECT_CLASS(g4_cached_text_parent_class)->finalize(o);
}

static void g4_cached_text_class_init(G4CachedTextClass *k)
{
	GTK_CELL_RENDERER_CLASS(k)->render = render;
	G_OBJECT_CLASS(k)->finalize = finalize;
}

static void g4_cached_text_init(G4CachedText *t)
{
	t->cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, cached_free);
}

GtkCellRenderer *cached_text_new(void)
{
	return g_object_new(g4_cached_text_get_type(), NULL);
}

/* The text the next draw shows (kept by the caller until then: a string of the row's Entry) */
void cached_text_set(GtkCellRenderer *r, const char *text)
{
	((G4CachedText *)r)->text = text;
	g_object_set(r, "text", text, NULL);   /* (for accessibility, and anything else that asks) */
}
