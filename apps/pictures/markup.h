/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Markup, as on the Mac: a toolbar of drawing tools (pen, highlighter, rectangle, oval,
 * line, arrow, text, signature), the colour and line width, and rotate, crop and size,
 * over a picture or a PDF. markup.c is the toolbar and the shapes; whoever shows the
 * picture or the PDF passes the pointer in, in its own coordinates (a picture's pixels,
 * a page's points), draws the shapes, and decides what Done, Crop and Rotate do:
 * pictures are flattened into the file, PDFs get real annotations. */
#pragma once

#include <gtk/gtk.h>

typedef enum {
	T_SELECT, T_PEN, T_HIGHLIGHT, T_RECT, T_OVAL, T_LINE, T_ARROW, T_TEXT, T_SIGN, T_CROP, T_COUNT
} MkTool;

typedef struct {
	double x, y;
} MkPt;

/* A shape: a stroke (pen, highlighter, signature: strokes split by a NAN point), a
 * box (rectangle, oval), a line or arrow (x0, y0 to x1, y1), or text at x0, y0. */
typedef struct {
	MkTool kind;
	GdkRGBA colour;
	double width;           /* the line's width, or the text's size */
	GArray *pts;            /* MkPt */
	double x0, y0, x1, y1;
	char *text;
	int page;
} MkShape;

MkShape *mk_shape_new(MkTool kind, int page);
MkShape *mk_shape_copy(const MkShape *s);
void mk_shape_free(MkShape *s);
void mk_shape_draw(cairo_t *cr, const MkShape *s);       /* in its own coordinates */
void mk_shape_bounds(const MkShape *s, double *x0, double *y0, double *x1, double *y1);
void mk_shape_move(MkShape *s, double dx, double dy);

typedef struct Markup Markup;

typedef struct {
	void (*redraw)(gpointer data);
	void (*done)(gpointer data);
	void (*duplicate)(gpointer data);
	void (*rotate)(gpointer data);
	void (*crop)(gpointer data, int page, double x0, double y0, double x1, double y1);
	void (*size)(gpointer data);            /* NULL: no Adjust Size (PDFs) */
	void (*undo)(gpointer data);
	/* A shape finished. Return TRUE to take it (a PDF makes an annotation of it);
	 * FALSE leaves it with Markup, drawn over the picture until saved. */
	gboolean (*finished)(gpointer data, MkShape *s);
	/* The highlighter on a PDF: text from a to b on a page (FALSE: no text there). */
	gboolean (*highlight)(gpointer data, int page, double ax, double ay, double bx, double by, const GdkRGBA *c);
} MarkupHooks;

Markup *markup_new(GtkWindow *parent, const MarkupHooks *hooks, gpointer data);
void markup_free(Markup *m);
GtkWidget *markup_bar(Markup *m);
MkTool markup_tool(Markup *m);
void markup_set_tool(Markup *m, MkTool t);
void markup_set_can_undo(Markup *m, gboolean can);
void markup_sign(Markup *m);    /* as the Sign button: a signature drawn first if there's none */

/* The pointer, in document units; scale: pixels a unit on screen now. Returns TRUE if
 * Markup used the press (a tool is chosen). */
gboolean markup_press(Markup *m, int page, double x, double y, double scale);
void markup_drag(Markup *m, double x, double y);
void markup_release(Markup *m, double x, double y);
gboolean markup_key(Markup *m, GdkEventKey *e);
/* The shapes Markup holds on a page (cr in that page's units), the one being drawn, and
 * the crop box being chosen. */
void markup_draw(Markup *m, cairo_t *cr, int page, double scale);
/* The shapes Markup holds (MkShape*), for flattening into a picture. */
GPtrArray *markup_shapes(Markup *m);
void markup_clear(Markup *m);
/* Every shape moved or turned with the picture (rotate, crop, size): fn on each point. */
void markup_transform(Markup *m, void (*fn)(double *x, double *y, gpointer d), gpointer d, double width_scale);
/* Undo the newest shape Markup holds; FALSE if it holds none. */
gboolean markup_undo_shape(Markup *m);
/* Its shapes, to go back to (pictures keep a copy with each step of their undo). */
GPtrArray *markup_save_shapes(Markup *m);
void markup_restore_shapes(Markup *m, GPtrArray *shapes);
