/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Icons view: a grid drawn here rather than a GtkIconView, which measures every
 * item's text on each change and so slows to a crawl with thousands of files on a
 * G4. The grid has fixed cells: laying it out costs nothing, and only what is on
 * screen is drawn. Selection is a bit in each Entry.
 *
 * Mouse: click selects, Cmd- or Ctrl-click adds, Shift-click selects a range, dragging
 * on the background draws a selection rectangle, dragging items drags them (to other
 * folders or other programs), double-click opens, clicking the name of the one
 * selected item renames it. Cmd-double-click or a middle click opens a folder in a new
 * tab.
 *
 * With Group By, the items come in sections, each under its title, each starting a
 * new row: a section's place is worked out once per layout, so drawing and hitting
 * cost no more than without.
 */
#include "files.h"
#include <math.h>
#include <string.h>

#define MARGIN 14
#define HEAD_H 30       /* a section's title */
#define SECT_GAP 8
#define CMD_MASK (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)

typedef struct {
	int start, n;       /* its items */
	double y0;          /* the top of its first row of cells (from the top of everything) */
	const char *title;  /* NULL: no sections */
} Sect;

struct Grid {
	Win *w;
	GtkWidget *box, *overlay, *area, *bar, *entry;
	GtkAdjustment *adj;
	GtkTreeModel *model;
	GPtrArray *rows;
	GArray *sects;      /* Sect, in order */
	gboolean dirty;
	int icon, cw, ch, cols, width, height;
	double cwf;
	int cursor, anchor;
	gboolean pressed, dragging, banding, defer, band_add;
	double px, py;
	int press_item;
	double bx0, by0, bx1, by1;
	GHashTable *band_base;
	int drop_item;
	guint rename_timer, changed_id;
	Entry *renaming;
	PangoLayout *layout, *head_layout;
	gulong sig[5];
	/* View Options: the grid's spacing, the names' size, under the icons or at their
	 * right, and pictures' previews (or their kind's icon) */
	int spacing, text_px;
	gboolean label_right, previews;
};

static int line_h(Grid *g)
{
	return g->text_px + 4;
}

static void grid_changed(Grid *g)
{
	win_selection_changed(g->w);
}

static void ensure_rows(Grid *g)
{
	if (!g->dirty && g->rows)
		return;
	if (!g->rows)
		g->rows = g_ptr_array_new();
	g_ptr_array_set_size(g->rows, 0);
	if (g->model) {
		GtkTreeIter it;
		gboolean ok = gtk_tree_model_get_iter_first(g->model, &it);
		while (ok) {
			Entry *e = row_entry(g->model, &it);
			if (e && !e->dummy)
				g_ptr_array_add(g->rows, e);
			ok = gtk_tree_model_iter_next(g->model, &it);
		}
	}
	g->dirty = FALSE;
	if (!g->sects)
		g->sects = g_array_new(FALSE, FALSE, sizeof(Sect));
	g_array_set_size(g->sects, 0);
	int group = g->w->group;
	Sect cur = {0, 0, 0, NULL};
	int rank = -1;
	for (guint i = 0; i < g->rows->len; i++) {
		Entry *e = g->rows->pdata[i];
		int r = group ? group_rank(e, group) : 0;
		if (i == 0 || r != rank) {
			if (i)
				g_array_append_val(g->sects, cur);
			cur.start = i;
			cur.n = 0;
			cur.title = group ? group_title(e, group) : NULL;
			rank = r;
		}
		cur.n++;
	}
	g_array_append_val(g->sects, cur);
	int n = g->rows->len;
	if (g->cursor >= n)
		g->cursor = n - 1;
	if (g->anchor >= n)
		g->anchor = n - 1;
}

static void relayout(Grid *g)
{
	ensure_rows(g);
	int W = gtk_widget_get_allocated_width(g->area), H = gtk_widget_get_allocated_height(g->area);
	g->width = W;
	g->height = H;
	if (g->label_right) {
		g->cw = g->icon + 160 + g->spacing;
		g->ch = MAX(g->icon, 2 * line_h(g)) + 12 + g->spacing / 2;
	} else {
		g->cw = MAX(g->icon + 40, 104) + g->spacing;
		g->ch = g->icon + 2 * line_h(g) + 20 + g->spacing;   /* (12 px names: icon + 52, as before) */
	}
	g->cols = MAX(1, (W - 2 * MARGIN) / g->cw);
	g->cwf = (double)MAX(g->cw, W - 2 * MARGIN) / g->cols;
	double y = MARGIN;
	for (guint k = 0; k < g->sects->len; k++) {
		Sect *sc = &g_array_index(g->sects, Sect, k);
		if (sc->title)
			y += HEAD_H;
		sc->y0 = y;
		y += ((sc->n + g->cols - 1) / g->cols) * g->ch;
		if (sc->title)
			y += SECT_GAP;
	}
	double total = y + MARGIN;
	double v = CLAMP(gtk_adjustment_get_value(g->adj), 0, MAX(0, total - H));
	gtk_adjustment_configure(g->adj, v, 0, MAX(total, H), g->ch / 2.0, H * .9, H);
}

static Sect *sect_of(Grid *g, int i)
{
	int lo = 0, hi = (int)g->sects->len - 1;
	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		if (g_array_index(g->sects, Sect, mid).start <= i)
			lo = mid;
		else
			hi = mid - 1;
	}
	return &g_array_index(g->sects, Sect, lo);
}

static void cell_rect(Grid *g, int i, double *x, double *y)
{
	Sect *sc = sect_of(g, i);
	int k = i - sc->start;
	*x = MARGIN + (k % g->cols) * g->cwf;
	*y = sc->y0 + (k / g->cols) * g->ch - gtk_adjustment_get_value(g->adj);
}

static void icon_rect(Grid *g, int i, GdkRectangle *r)
{
	double x, y;
	cell_rect(g, i, &x, &y);
	r->x = g->label_right ? (int)(x + 6) : (int)(x + (g->cwf - g->icon) / 2);
	r->y = g->label_right ? (int)(y + (g->ch - g->icon) / 2) : (int)(y + 4);
	r->width = g->icon;
	r->height = g->icon;
}

static void label_rect(Grid *g, int i, GdkRectangle *r)
{
	double x, y;
	cell_rect(g, i, &x, &y);
	if (g->label_right) {
		r->x = (int)(x + 6 + g->icon + 6);
		r->width = (int)(g->cwf - g->icon - 18);
		r->height = 2 * line_h(g) + 2;
		r->y = (int)(y + (g->ch - r->height) / 2);
		return;
	}
	r->x = (int)(x + 3);
	r->y = (int)(y + 4 + g->icon + 4);
	r->width = (int)(g->cwf - 6);
	r->height = 2 * line_h(g) + 2;
}

static int hit(Grid *g, double x, double y)
{
	ensure_rows(g);
	double Y = y + gtk_adjustment_get_value(g->adj), cx = x - MARGIN;
	if (cx < 0 || !g->cols)
		return -1;
	int col = (int)(cx / g->cwf);
	if (col >= g->cols)
		return -1;
	int i = -1;
	for (guint k = 0; k < g->sects->len && i < 0; k++) {
		Sect *sc = &g_array_index(g->sects, Sect, k);
		double h = ((sc->n + g->cols - 1) / g->cols) * g->ch;
		if (Y >= sc->y0 && Y < sc->y0 + h) {
			int j = (int)((Y - sc->y0) / g->ch) * g->cols + col;
			if (j >= sc->n)
				return -1;
			i = sc->start + j;
		}
	}
	if (i < 0)
		return -1;
	GdkRectangle ir, lr;
	icon_rect(g, i, &ir);
	label_rect(g, i, &lr);
	if (x >= ir.x - 4 && x < ir.x + ir.width + 4 && y >= ir.y - 2 && y < ir.y + ir.height + 2)
		return i;
	if (x >= lr.x && x < lr.x + lr.width && y >= lr.y && y < lr.y + lr.height)
		return i;
	return -1;
}

static Entry *row(Grid *g, int i)
{
	return i >= 0 && i < (int)g->rows->len ? g->rows->pdata[i] : NULL;
}

static void clear_sel(Grid *g)
{
	for (guint i = 0; i < g->rows->len; i++)
		((Entry *)g->rows->pdata[i])->sel = 0;
}

static void select_only(Grid *g, int i)
{
	clear_sel(g);
	Entry *e = row(g, i);
	if (e)
		e->sel = 1;
	g->cursor = g->anchor = i;
}

static void scroll_to(Grid *g, int i)
{
	if (i < 0 || !g->cols || i >= (int)g->rows->len)
		return;
	Sect *sc = sect_of(g, i);
	int k = i - sc->start;
	double top = sc->y0 + (k / g->cols) * g->ch, v = gtk_adjustment_get_value(g->adj);
	int H = g->height;
	/* The first row of a section brings its title into view with it. */
	double above = k < g->cols && sc->title ? HEAD_H : 0;
	if (top - MARGIN - above < v)
		gtk_adjustment_set_value(g->adj, MAX(0, top - MARGIN - above));
	else if (top + g->ch + MARGIN > v + H)
		gtk_adjustment_set_value(g->adj, top + g->ch + MARGIN - H);
}

/* ---- Drawing ---- */

static void draw_label(Grid *g, cairo_t *cr, Entry *e, int i, gboolean focus)
{
	GdkRectangle lr;
	label_rect(g, i, &lr);
	PangoLayout *l = g->layout;
	pango_layout_set_text(l, e->name, entry_label_len(e));   /* (an extension hidden, as Preferences says) */
	pango_layout_set_width(l, lr.width * PANGO_SCALE);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	if (g->label_right && lh < lr.height - 2)   /* one line at the right: on the icon's middle */
		lr.y += (lr.height - 2 - lh) / 2;
	if (e->sel) {
		PangoLayoutIter *it = pango_layout_get_iter(l);
		do {
			PangoRectangle log;
			pango_layout_iter_get_line_extents(it, NULL, &log);
			double x = lr.x + log.x / PANGO_SCALE - 5, y = lr.y + log.y / PANGO_SCALE, w = log.width / PANGO_SCALE + 10,
			       h = log.height / PANGO_SCALE;
			rounded(cr, x, y, w, h + 1, (h + 1) / 2.0);
			set_rgb(cr, focus ? C_ACCENT : C_UNFOCUSED, 1);
			cairo_fill(cr);
		} while (pango_layout_iter_next_line(it));
		pango_layout_iter_free(it);
	}
	set_rgb(cr, e->sel && focus ? 0xffffff : C_TEXT, 1);
	cairo_move_to(cr, lr.x, lr.y);
	pango_cairo_show_layout(cr, l);
	if (e->tags) {
		/* Its tags' dots, just before the name's first line, as Catalina puts them. */
		PangoLayoutIter *it = pango_layout_get_iter(l);
		PangoRectangle log;
		pango_layout_iter_get_line_extents(it, NULL, &log);
		pango_layout_iter_free(it);
		double x0 = lr.x + log.x / PANGO_SCALE, h = log.height / PANGO_SCALE;
		double dw = tags_dots_width(e->tags, 4);
		tags_draw_dots(cr, e->tags, x0 - dw - (e->sel ? 6 : 2), lr.y + log.y / PANGO_SCALE + h / 2.0, 4, 0xffffff);
	}
}

static void draw_alias_badge(cairo_t *cr, GdkRectangle *r)
{
	double s = MAX(10, r->width / 4.0), x = r->x + 1, y = r->y + r->height - s - 1;
	rounded(cr, x, y, s, s, 2);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .45);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	cairo_set_line_width(cr, MAX(1.5, s / 7));
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_move_to(cr, x + s * .28, y + s * .75);
	cairo_curve_to(cr, x + s * .28, y + s * .45, x + s * .45, y + s * .3, x + s * .72, y + s * .3);
	cairo_move_to(cr, x + s * .5, y + s * .15);
	cairo_line_to(cr, x + s * .74, y + s * .3);
	cairo_line_to(cr, x + s * .55, y + s * .5);
	cairo_stroke(cr);
}

static gboolean on_draw(GtkWidget *a, cairo_t *cr, Grid *g)
{
	ensure_rows(g);
	if (g->width != gtk_widget_get_allocated_width(a) || g->height != gtk_widget_get_allocated_height(a))
		relayout(g);
	set_rgb(cr, C_CONTENT, 1);
	cairo_paint(cr);
	if (!g->layout) {
		g->layout = gtk_widget_create_pango_layout(a, NULL);
		PangoFontDescription *fd = pango_font_description_from_string("Inter");
		pango_font_description_set_absolute_size(fd, g->text_px * PANGO_SCALE);
		pango_layout_set_font_description(g->layout, fd);
		pango_font_description_free(fd);
		pango_layout_set_alignment(g->layout, g->label_right ? PANGO_ALIGN_LEFT : PANGO_ALIGN_CENTER);
		pango_layout_set_wrap(g->layout, PANGO_WRAP_WORD_CHAR);
		pango_layout_set_ellipsize(g->layout, PANGO_ELLIPSIZE_MIDDLE);
		pango_layout_set_height(g->layout, -2);
	}
	GtkWidget *top = gtk_widget_get_toplevel(a);
	gboolean focus = gtk_widget_has_focus(a) && GTK_IS_WINDOW(top) && gtk_window_is_active(GTK_WINDOW(top));
	double v = gtk_adjustment_get_value(g->adj);
	int H = g->height, n = g->rows->len, last = -1;
	for (guint k = 0; k < g->sects->len; k++) {
		Sect *sc = &g_array_index(g->sects, Sect, k);
		int srows = (sc->n + g->cols - 1) / g->cols;
		double top = sc->y0 - (sc->title ? HEAD_H : 0), bot = sc->y0 + srows * g->ch;
		if (bot < v || top > v + H)
			continue;
		if (sc->title) {
			/* The section's title over a hairline, as Catalina's groups have. */
			if (!g->head_layout) {
				g->head_layout = gtk_widget_create_pango_layout(a, NULL);
				PangoFontDescription *fd = pango_font_description_from_string("Inter Bold 12px");
				pango_layout_set_font_description(g->head_layout, fd);
				pango_font_description_free(fd);
			}
			pango_layout_set_text(g->head_layout, sc->title, -1);
			double hy = top - v;
			set_rgb(cr, C_TEXT, 1);
			cairo_move_to(cr, MARGIN + 4, hy + 6);
			pango_cairo_show_layout(cr, g->head_layout);
			cairo_rectangle(cr, MARGIN, hy + HEAD_H - 5, g->width - 2 * MARGIN, 1);
			set_rgb(cr, C_SEPARATOR, 1);
			cairo_fill(cr);
		}
		int r0 = MAX(0, (int)((v - sc->y0) / g->ch)), r1 = MIN(srows - 1, (int)((v + H - sc->y0) / g->ch));
		for (int r = r0; r <= r1; r++)
			for (int c = 0; c < g->cols; c++) {
				int j = r * g->cols + c;
				if (j >= sc->n)
					break;
				int i = sc->start + j;
				last = MAX(last, i);
				Entry *e = g->rows->pdata[i];
				GdkRectangle ir;
				icon_rect(g, i, &ir);
				if (e->sel || i == g->drop_item) {
					rounded(cr, ir.x - 4, ir.y - 3, ir.width + 8, ir.height + 6, 5);
					if (i == g->drop_item) {
						set_rgb(cr, C_ACCENT, .18);
						cairo_fill_preserve(cr);
						set_rgb(cr, C_ACCENT, 1);
						cairo_set_line_width(cr, 2);
						cairo_stroke(cr);
					} else {
						cairo_set_source_rgba(cr, 0, 0, 0, .11);
						cairo_fill(cr);
					}
				}
				gboolean mine = g->previews && e->thumb && e->thumb_size == g->icon && !e->thumb_plain;
				if (g->previews && e->can_thumb && !mine && (!e->thumb_asked || e->thumb_px != g->icon || e->thumb_plain))
					thumbs_request(e, FALSE, g->icon);
				cairo_surface_t *sf = mine ? e->thumb : icon_surface(e->icon, g->icon);
				cairo_set_source_surface(cr, sf, ir.x, ir.y);
				if (e->hidden)
					cairo_paint_with_alpha(cr, .5);
				else
					cairo_paint(cr);
				if (e->is_link)
					draw_alias_badge(cr, &ir);
				if (e != g->renaming)
					draw_label(g, cr, e, i, focus);
			}
	}
	/* Ask for the next screenful's pictures as well, so scrolling finds them ready. */
	for (int i = last + 1; i < MIN(n, last + 1 + 2 * g->cols * MAX(1, H / g->ch)); i++) {
		Entry *e = g->rows->pdata[i];
		if (g->previews && e->can_thumb && (!e->thumb_asked || e->thumb_px != g->icon || e->thumb_plain))
			thumbs_request(e, FALSE, g->icon);
	}
	if (g->banding) {
		double x = MIN(g->bx0, g->bx1), y = MIN(g->by0, g->by1) - v, w = fabs(g->bx1 - g->bx0), h = fabs(g->by1 - g->by0);
		cairo_rectangle(cr, x + .5, y + .5, w, h);
		set_rgb(cr, C_ACCENT, .14);
		cairo_fill_preserve(cr);
		set_rgb(cr, C_ACCENT, .8);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	}
	return TRUE;
}

/* ---- Model ---- */

static void on_rows_changed(Grid *g)
{
	g->dirty = TRUE;
	g->width = -1;
	gtk_widget_queue_draw(g->area);
}

static gboolean changed_idle(gpointer p)
{
	Grid *g = p;
	g->changed_id = 0;
	grid_changed(g);
	return G_SOURCE_REMOVE;
}

static void on_row_inserted(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, Grid *g)
{
	(void)m;
	(void)it;
	if (gtk_tree_path_get_depth(p) == 1)
		on_rows_changed(g);
}

static void on_row_deleted(GtkTreeModel *m, GtkTreePath *p, Grid *g)
{
	(void)m;
	if (gtk_tree_path_get_depth(p) == 1) {
		on_rows_changed(g);
		/* Something chosen may have gone. */
		if (!g->changed_id)
			g->changed_id = g_idle_add_full(G_PRIORITY_HIGH_IDLE, changed_idle, g, NULL);
	}
}

static void on_reordered(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, gpointer o, Grid *g)
{
	(void)m;
	(void)it;
	(void)o;
	if (gtk_tree_path_get_depth(p) == 0)
		on_rows_changed(g);
}

static void on_row_changed(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, Grid *g)
{
	(void)m;
	(void)it;
	if (gtk_tree_path_get_depth(p) == 1)
		gtk_widget_queue_draw(g->area);
}

void grid_set_model(Grid *g, GtkTreeModel *m)
{
	if (g->model) {
		for (int i = 0; i < 5; i++)
			g_signal_handler_disconnect(g->model, g->sig[i]);
		g_object_unref(g->model);
	}
	g->model = m ? g_object_ref(m) : NULL;
	if (m) {
		g->sig[0] = g_signal_connect(m, "row-inserted", G_CALLBACK(on_row_inserted), g);
		g->sig[1] = g_signal_connect(m, "row-deleted", G_CALLBACK(on_row_deleted), g);
		g->sig[2] = g_signal_connect(m, "rows-reordered", G_CALLBACK(on_reordered), g);
		g->sig[3] = g_signal_connect(m, "row-changed", G_CALLBACK(on_row_changed), g);
		g->sig[4] = g_signal_connect_swapped(m, "row-has-child-toggled", G_CALLBACK(gtk_widget_queue_draw), g->area);
	}
	g->dirty = TRUE;
	g->cursor = g->anchor = -1;
	gtk_adjustment_set_value(g->adj, 0);
	relayout(g);
	gtk_widget_queue_draw(g->area);
}

void grid_set_look(Grid *g, int spacing, int text_px, gboolean label_right, gboolean previews)
{
	g->spacing = CLAMP(spacing, 0, 60);
	g->text_px = CLAMP(text_px, 10, 16);
	g->label_right = label_right;
	g->previews = previews;
	g_clear_object(&g->layout);       /* made again with the new size and alignment */
	g->width = -1;                    /* laid out again at the next draw */
	gtk_widget_queue_draw(g->area);
}

void grid_set_icon_size(Grid *g, int size)
{
	ensure_rows(g);
	int first = g->cursor;
	if (first < 0)
		for (guint i = 0; i < g->rows->len; i++)
			if (((Entry *)g->rows->pdata[i])->sel) {
				first = i;
				break;
			}
	g->icon = size;
	/* Previews are made again at the new size as they come into view. */
	for (guint i = 0; i < g->rows->len; i++)
		((Entry *)g->rows->pdata[i])->thumb_asked = 0;
	relayout(g);
	if (first >= 0)
		scroll_to(g, first);
	gtk_widget_queue_draw(g->area);
}

GList *grid_selected(Grid *g)
{
	ensure_rows(g);
	GList *l = NULL;
	for (int i = g->rows->len - 1; i >= 0; i--)
		if (((Entry *)g->rows->pdata[i])->sel)
			l = g_list_prepend(l, g->rows->pdata[i]);
	return l;
}

void grid_select(Grid *g, GList *files, gboolean scroll)
{
	ensure_rows(g);
	clear_sel(g);
	int first = -1;
	for (guint i = 0; i < g->rows->len; i++) {
		Entry *e = g->rows->pdata[i];
		for (GList *f = files; f; f = f->next)
			if (g_file_equal(f->data, e->file)) {
				e->sel = 1;
				if (first < 0)
					first = i;
				break;
			}
	}
	g->cursor = g->anchor = first;
	if (scroll && first >= 0) {
		relayout(g);
		scroll_to(g, first);
	}
	gtk_widget_queue_draw(g->area);
	grid_changed(g);
}

void grid_select_all(Grid *g)
{
	ensure_rows(g);
	for (guint i = 0; i < g->rows->len; i++)
		((Entry *)g->rows->pdata[i])->sel = 1;
	gtk_widget_queue_draw(g->area);
	grid_changed(g);
}

/* Group By changed: the sections are made again. */
void grid_regroup(Grid *g)
{
	g->dirty = TRUE;
	g->width = -1;
	gtk_widget_queue_draw(g->area);
}

void grid_focus(Grid *g)
{
	gtk_widget_grab_focus(g->area);
}

/* ---- Renaming in place ---- */

static void rename_end(Grid *g, gboolean commit)
{
	if (!g->entry)
		return;
	GtkWidget *en = g->entry;
	Entry *e = g->renaming;
	g->entry = NULL;
	g->renaming = NULL;
	char *text = g_strdup(gtk_entry_get_text(GTK_ENTRY(en)));
	gboolean had_focus = gtk_widget_has_focus(en);
	gtk_widget_destroy(en);
	if (commit && e && *text && strcmp(text, e->name)) {
		GFile *f = g_object_ref(e->file);
		ops_rename(GTK_WINDOW(g->w->window), f, text);
		g_object_unref(f);
	}
	g_free(text);
	if (had_focus || !commit)
		gtk_widget_grab_focus(g->area);
	gtk_widget_queue_draw(g->area);
}

static void on_rename_activate(GtkEntry *en, Grid *g)
{
	(void)en;
	rename_end(g, TRUE);
}

static gboolean on_rename_key(GtkWidget *en, GdkEventKey *e, Grid *g)
{
	(void)en;
	if (e->keyval == GDK_KEY_Escape) {
		rename_end(g, FALSE);
		return TRUE;
	}
	if (e->keyval == GDK_KEY_Tab) {
		rename_end(g, TRUE);
		return TRUE;
	}
	return FALSE;
}

static gboolean on_rename_focus_out(GtkWidget *en, GdkEvent *e, Grid *g)
{
	(void)en;
	(void)e;
	rename_end(g, TRUE);
	return FALSE;
}

static gboolean select_stem(gpointer p)
{
	GtkWidget *en = p;
	const char *t = gtk_entry_get_text(GTK_ENTRY(en));
	const char *dot = strrchr(t, '.');
	int end = dot && dot != t ? (int)g_utf8_pointer_to_offset(t, dot) : -1;
	gtk_editable_select_region(GTK_EDITABLE(en), 0, end);
	g_object_unref(en);
	return G_SOURCE_REMOVE;
}

void grid_rename(Grid *g)
{
	ensure_rows(g);
	int idx = -1, count = 0;
	for (guint i = 0; i < g->rows->len; i++)
		if (((Entry *)g->rows->pdata[i])->sel) {
			if (idx < 0)
				idx = i;
			count++;
		}
	if (count != 1)
		return;
	Entry *e = g->rows->pdata[idx];
	if (e->is_app || file_is_trash(e->file))
		return;
	rename_end(g, FALSE);
	scroll_to(g, idx);
	GdkRectangle lr;
	label_rect(g, idx, &lr);
	GtkWidget *en = gtk_entry_new();
	add_class(en, "rename");
	char *shown = entry_label(e);
	gtk_entry_set_text(GTK_ENTRY(en), shown);
	g_free(shown);
	gtk_entry_set_alignment(GTK_ENTRY(en), g->label_right ? 0 : .5);
	gtk_entry_set_width_chars(GTK_ENTRY(en), 4);
	gtk_entry_set_has_frame(GTK_ENTRY(en), TRUE);
	int w = MAX(lr.width + 16, 120);
	gtk_widget_set_size_request(en, w, -1);
	gtk_widget_set_halign(en, GTK_ALIGN_START);
	gtk_widget_set_valign(en, GTK_ALIGN_START);
	gtk_widget_set_margin_start(en, g->label_right ? MAX(0, lr.x - 4) : MAX(0, lr.x + lr.width / 2 - w / 2));
	gtk_widget_set_margin_top(en, MAX(0, lr.y - 3));
	gtk_overlay_add_overlay(GTK_OVERLAY(g->overlay), en);
	g->entry = en;
	g->renaming = e;
	g_signal_connect(en, "activate", G_CALLBACK(on_rename_activate), g);
	g_signal_connect(en, "key-press-event", G_CALLBACK(on_rename_key), g);
	g_signal_connect(en, "focus-out-event", G_CALLBACK(on_rename_focus_out), g);
	gtk_widget_show(en);
	gtk_widget_grab_focus(en);
	g_idle_add(select_stem, g_object_ref(en));
	gtk_widget_queue_draw(g->area);
}

static gboolean rename_later(gpointer p)
{
	Grid *g = p;
	g->rename_timer = 0;
	grid_rename(g);
	return G_SOURCE_REMOVE;
}

/* ---- Mouse ---- */

static void band_update(Grid *g)
{
	double x0 = MIN(g->bx0, g->bx1), x1 = MAX(g->bx0, g->bx1), y0 = MIN(g->by0, g->by1), y1 = MAX(g->by0, g->by1);
	double v = gtk_adjustment_get_value(g->adj);
	for (guint i = 0; i < g->rows->len; i++) {
		Entry *e = g->rows->pdata[i];
		GdkRectangle ir, lr;
		icon_rect(g, i, &ir);
		label_rect(g, i, &lr);
		double ix0 = MIN(ir.x, lr.x + lr.width / 3.0), ix1 = MAX(ir.x + ir.width, lr.x + lr.width * 2 / 3.0);
		double iy0 = ir.y + v, iy1 = lr.y + 16 + v;
		gboolean in = ix0 < x1 && ix1 > x0 && iy0 < y1 && iy1 > y0;
		gboolean base = g->band_base && g_hash_table_contains(g->band_base, e);
		e->sel = g->band_add ? (base != in) : in;
	}
	gtk_widget_queue_draw(g->area);
	grid_changed(g);
}

static gboolean on_press(GtkWidget *a, GdkEventButton *ev, Grid *g)
{
	gtk_widget_grab_focus(a);
	if (g->entry)
		rename_end(g, TRUE);
	ensure_rows(g);
	int i = hit(g, ev->x, ev->y);
	gboolean cmd = (ev->state & CMD_MASK) != 0, shift = (ev->state & GDK_SHIFT_MASK) != 0;
	if (ev->type == GDK_2BUTTON_PRESS && ev->button == 1) {
		if (g->rename_timer) {
			g_source_remove(g->rename_timer);
			g->rename_timer = 0;
		}
		g->pressed = FALSE;
		g->defer = FALSE;
		if (i >= 0) {
			/* (A Cmd-click's second click took it out of the choice again: it is put back.) */
			row(g, i)->sel = 1;
			GList *sel = grid_selected(g);
			if (ev->state & CMD_MASK)
				win_open_cmd(g->w, sel);
			else
				win_open(g->w, sel, FALSE);
			g_list_free(sel);
		}
		return TRUE;
	}
	if (ev->type != GDK_BUTTON_PRESS)
		return TRUE;
	if (g->rename_timer) {
		g_source_remove(g->rename_timer);
		g->rename_timer = 0;
	}
	if (ev->button == 3) {
		Entry *e = row(g, i);
		if (e && !e->sel)
			select_only(g, i);
		else if (!e)
			clear_sel(g);
		gtk_widget_queue_draw(a);
		grid_changed(g);
		win_popup_menu(g->w, (GdkEvent *)ev, e != NULL);
		return TRUE;
	}
	if (ev->button == 2) {
		Entry *e = row(g, i);
		if (e && e->is_dir) {
			GList *l = g_list_prepend(NULL, e);
			win_open_cmd(g->w, l);
			g_list_free(l);
		}
		return TRUE;
	}
	if (ev->button != 1)
		return FALSE;
	g->pressed = TRUE;
	g->dragging = FALSE;
	g->defer = FALSE;
	g->px = ev->x;
	g->py = ev->y;
	g->press_item = i;
	if (i >= 0) {
		Entry *e = row(g, i);
		if (cmd) {
			e->sel = !e->sel;
			g->anchor = i;
		} else if (shift && g->anchor >= 0) {
			clear_sel(g);
			for (int k = MIN(g->anchor, i); k <= MAX(g->anchor, i); k++)
				((Entry *)g->rows->pdata[k])->sel = 1;
		} else if (e->sel) {
			g->defer = TRUE;  /* maybe the start of a drag of everything chosen */
		} else
			select_only(g, i);
		g->cursor = i;
	} else {
		if (!cmd && !shift)
			clear_sel(g);
		g->banding = TRUE;
		g->band_add = cmd || shift;
		g_clear_pointer(&g->band_base, g_hash_table_destroy);
		if (g->band_add) {
			g->band_base = g_hash_table_new(NULL, NULL);
			for (guint k = 0; k < g->rows->len; k++)
				if (((Entry *)g->rows->pdata[k])->sel)
					g_hash_table_add(g->band_base, g->rows->pdata[k]);
		}
		g->bx0 = g->bx1 = ev->x;
		g->by0 = g->by1 = ev->y + gtk_adjustment_get_value(g->adj);
	}
	gtk_widget_queue_draw(a);
	grid_changed(g);
	return TRUE;
}

static gboolean on_motion(GtkWidget *a, GdkEventMotion *ev, Grid *g)
{
	if (!g->pressed)
		return FALSE;
	if (g->banding) {
		double v = gtk_adjustment_get_value(g->adj);
		if (ev->y < 0)
			gtk_adjustment_set_value(g->adj, v - 12);
		else if (ev->y > g->height)
			gtk_adjustment_set_value(g->adj, v + 12);
		g->bx1 = CLAMP(ev->x, 0, g->width);
		g->by1 = CLAMP(ev->y, 0, g->height) + gtk_adjustment_get_value(g->adj);
		band_update(g);
		return TRUE;
	}
	if (g->press_item >= 0 && !g->dragging && gtk_drag_check_threshold(a, (int)g->px, (int)g->py, (int)ev->x, (int)ev->y)) {
		Entry *e = row(g, g->press_item);
		if (e && !e->sel) {
			e->sel = 1;
			grid_changed(g);
		}
		g->dragging = TRUE;
		g->defer = FALSE;
		g->pressed = FALSE;
		GtkTargetList *tl = gtk_target_list_new(uri_targets, n_uri_targets);
		gtk_drag_begin_with_coordinates(a, tl, GDK_ACTION_COPY | GDK_ACTION_MOVE, 1, (GdkEvent *)ev, (int)g->px, (int)g->py);
		gtk_target_list_unref(tl);
	}
	return TRUE;
}

static gboolean on_release(GtkWidget *a, GdkEventButton *ev, Grid *g)
{
	(void)a;
	if (ev->button != 1)
		return FALSE;
	if (g->banding) {
		g->banding = FALSE;
		g_clear_pointer(&g->band_base, g_hash_table_destroy);
		gtk_widget_queue_draw(g->area);
	}
	if (g->defer && !g->dragging && g->press_item >= 0) {
		int count = 0;
		for (guint i = 0; i < g->rows->len; i++)
			count += ((Entry *)g->rows->pdata[i])->sel;
		select_only(g, g->press_item);
		GdkRectangle lr;
		label_rect(g, g->press_item, &lr);
		/* A second click on the name of the one thing chosen renames it. */
		if (count == 1 && ev->y >= lr.y && ev->y < lr.y + lr.height)
			g->rename_timer = g_timeout_add(650, rename_later, g);
		gtk_widget_queue_draw(g->area);
		grid_changed(g);
	}
	g->pressed = FALSE;
	g->defer = FALSE;
	return TRUE;
}

static gboolean on_scroll(GtkWidget *a, GdkEventScroll *ev, Grid *g)
{
	(void)a;
	double v = gtk_adjustment_get_value(g->adj), d = 0;
	if (ev->direction == GDK_SCROLL_UP)
		d = -g->ch * .6;
	else if (ev->direction == GDK_SCROLL_DOWN)
		d = g->ch * .6;
	else if (ev->direction == GDK_SCROLL_SMOOTH)
		d = ev->delta_y * g->ch * .6;
	if (g->entry)
		rename_end(g, TRUE);
	gtk_adjustment_set_value(g->adj, v + d);
	return TRUE;
}

static gboolean on_key(GtkWidget *a, GdkEventKey *ev, Grid *g)
{
	(void)a;
	ensure_rows(g);
	int n = g->rows->len, i = g->cursor;
	if (!n)
		return FALSE;
	int per_page = MAX(1, g->height / g->ch) * g->cols;
	int to = i;
	switch (ev->keyval) {
	case GDK_KEY_Left: to = i < 0 ? 0 : i - 1; break;
	case GDK_KEY_Right: to = i < 0 ? 0 : i + 1; break;
	case GDK_KEY_Up:
	case GDK_KEY_Down: {
		if (i < 0) {
			to = 0;
			break;
		}
		/* Up and down go by rows as drawn, into the section before or after. */
		Sect *sc = sect_of(g, i);
		int k = i - sc->start, col = k % g->cols, si = (int)(sc - &g_array_index(g->sects, Sect, 0));
		if (ev->keyval == GDK_KEY_Up) {
			if (k >= g->cols)
				to = i - g->cols;
			else if (si > 0) {
				Sect *p = &g_array_index(g->sects, Sect, si - 1);
				int lastrow = (p->n - 1) / g->cols;
				to = p->start + lastrow * g->cols + MIN(col, p->n - 1 - lastrow * g->cols);
			}
		} else {
			if ((k / g->cols + 1) * g->cols < sc->n)
				to = MIN(i + g->cols, sc->start + sc->n - 1);
			else if (si + 1 < (int)g->sects->len) {
				Sect *nx = &g_array_index(g->sects, Sect, si + 1);
				to = nx->start + MIN(col, nx->n - 1);
			}
		}
		break;
	}
	case GDK_KEY_Home: to = 0; break;
	case GDK_KEY_End: to = n - 1; break;
	case GDK_KEY_Page_Up: to = MAX(0, i - per_page); break;
	case GDK_KEY_Page_Down: to = MIN(n - 1, i + per_page); break;
	default: return FALSE;
	}
	to = CLAMP(to, 0, n - 1);
	if ((ev->state & GDK_SHIFT_MASK) && g->anchor >= 0) {
		clear_sel(g);
		for (int k = MIN(g->anchor, to); k <= MAX(g->anchor, to); k++)
			((Entry *)g->rows->pdata[k])->sel = 1;
		g->cursor = to;
	} else
		select_only(g, to);
	scroll_to(g, to);
	gtk_widget_queue_draw(g->area);
	grid_changed(g);
	return TRUE;
}

static gboolean on_focus_change(GtkWidget *a, GdkEvent *e, Grid *g)
{
	(void)e;
	(void)g;
	gtk_widget_queue_draw(a);
	return FALSE;
}

/* ---- Drag and drop ---- */

static void on_drag_begin(GtkWidget *a, GdkDragContext *ctx, Grid *g)
{
	(void)a;
	GList *sel = grid_selected(g);
	g_list_free_full(dnd_own, g_object_unref);
	dnd_own = NULL;
	for (GList *l = sel; l; l = l->next)
		dnd_own = g_list_append(dnd_own, g_object_ref(((Entry *)l->data)->file));
	Entry *e = row(g, g->press_item);
	if (!e && sel)
		e = sel->data;
	if (e) {
		cairo_surface_t *s = e->thumb && e->thumb_size == g->icon && !e->thumb_plain ? e->thumb : icon_surface(e->icon, g->icon);
		GdkRectangle ir;
		icon_rect(g, g->press_item >= 0 ? g->press_item : 0, &ir);
		cairo_surface_t *icon = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, g->icon, g->icon);
		cairo_t *cr = cairo_create(icon);
		cairo_set_source_surface(cr, s, 0, 0);
		cairo_paint_with_alpha(cr, .75);
		if (g_list_length(sel) > 1) {
			char n[16];
			snprintf(n, sizeof n, "%u", g_list_length(sel));
			cairo_select_font_face(cr, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
			cairo_set_font_size(cr, 11);
			cairo_text_extents_t te;
			cairo_text_extents(cr, n, &te);
			double bw = MAX(18, te.width + 10);
			rounded(cr, g->icon - bw, 0, bw, 18, 9);
			cairo_set_source_rgb(cr, .9, .1, .1);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_move_to(cr, g->icon - bw + (bw - te.width) / 2 - te.x_bearing, 13);
			cairo_show_text(cr, n);
		}
		cairo_destroy(cr);
		cairo_surface_set_device_offset(icon, -(g->px - ir.x), -(g->py - ir.y));
		gtk_drag_set_icon_surface(ctx, icon);
		cairo_surface_destroy(icon);
	}
	g_list_free(sel);
}

static void on_drag_data_get(GtkWidget *a, GdkDragContext *ctx, GtkSelectionData *data, guint info, guint time, Grid *g)
{
	(void)a;
	(void)ctx;
	(void)info;
	(void)time;
	GList *sel = grid_selected(g), *files = NULL;
	for (GList *l = sel; l; l = l->next)
		files = g_list_append(files, ((Entry *)l->data)->file);
	dnd_set_uris(data, files);
	g_list_free(files);
	g_list_free(sel);
}

static void on_drag_end(GtkWidget *a, GdkDragContext *ctx, Grid *g)
{
	(void)a;
	(void)ctx;
	g->dragging = FALSE;
	g->pressed = FALSE;
	g_list_free_full(dnd_own, g_object_unref);
	dnd_own = NULL;
}

/* Where a drop at (x, y) goes: a folder under the pointer, or this folder. */
static GFile *drop_dest(GtkWidget *a, int x, int y, gpointer data)
{
	(void)a;
	Grid *g = data;
	int i = hit(g, x, y);
	Entry *e = row(g, i);
	if (e && e->is_dir && !(dnd_own && e->sel))
		return g_object_ref(e->file);
	return g->w->location ? g_object_ref(g->w->location) : NULL;
}

static void drop_highlight(GtkWidget *a, int x, int y, gboolean on, gpointer data)
{
	Grid *g = data;
	int i = on ? hit(g, x, y) : -1;
	Entry *e = row(g, i);
	if (!e || !e->is_dir || (dnd_own && e->sel))
		i = -1;
	if (i != g->drop_item) {
		g->drop_item = i;
		gtk_widget_queue_draw(a);
	}
}

/* ---- Making it ---- */

static void on_adj(GtkAdjustment *adj, Grid *g)
{
	(void)adj;
	if (g->entry)
		rename_end(g, TRUE);
	gtk_widget_queue_draw(g->area);
}

static void on_size(GtkWidget *a, GdkRectangle *r, Grid *g)
{
	(void)a;
	(void)r;
	relayout(g);
}

Grid *grid_new(Win *w)
{
	Grid *g = g_new0(Grid, 1);
	g->w = w;
	g->icon = w->icon_size;
	g->text_px = 12;
	g->previews = TRUE;
	g->cursor = g->anchor = g->drop_item = g->press_item = -1;
	g->dirty = TRUE;
	g->adj = gtk_adjustment_new(0, 0, 1, 10, 100, 100);
	g->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(g->box, "content");
	g->overlay = gtk_overlay_new();
	g->area = gtk_drawing_area_new();
	gtk_widget_set_can_focus(g->area, TRUE);
	gtk_widget_add_events(g->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK |
					       GDK_SMOOTH_SCROLL_MASK | GDK_KEY_PRESS_MASK | GDK_FOCUS_CHANGE_MASK);
	gtk_container_add(GTK_CONTAINER(g->overlay), g->area);
	gtk_box_pack_start(GTK_BOX(g->box), g->overlay, TRUE, TRUE, 0);
	g->bar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, g->adj);
	gtk_box_pack_start(GTK_BOX(g->box), g->bar, FALSE, FALSE, 0);
	g_signal_connect(g->adj, "value-changed", G_CALLBACK(on_adj), g);
	g_signal_connect(g->area, "draw", G_CALLBACK(on_draw), g);
	g_signal_connect(g->area, "size-allocate", G_CALLBACK(on_size), g);
	g_signal_connect(g->area, "button-press-event", G_CALLBACK(on_press), g);
	g_signal_connect(g->area, "motion-notify-event", G_CALLBACK(on_motion), g);
	g_signal_connect(g->area, "button-release-event", G_CALLBACK(on_release), g);
	g_signal_connect(g->area, "scroll-event", G_CALLBACK(on_scroll), g);
	g_signal_connect(g->area, "key-press-event", G_CALLBACK(on_key), g);
	g_signal_connect(g->area, "focus-in-event", G_CALLBACK(on_focus_change), g);
	g_signal_connect(g->area, "focus-out-event", G_CALLBACK(on_focus_change), g);
	g_signal_connect(g->area, "drag-begin", G_CALLBACK(on_drag_begin), g);
	g_signal_connect(g->area, "drag-data-get", G_CALLBACK(on_drag_data_get), g);
	g_signal_connect(g->area, "drag-end", G_CALLBACK(on_drag_end), g);
	drop_setup(g->area, drop_dest, drop_highlight, g);
	return g;
}

GtkWidget *grid_widget(Grid *g)
{
	return g->box;
}

void grid_free(Grid *g)
{
	/* Its widgets go after the window's destroy signal: nothing of theirs may call back here. */
	g_signal_handlers_disconnect_by_data(g->area, g);
	g_signal_handlers_disconnect_by_data(g->adj, g);
	if (g->entry)
		g_signal_handlers_disconnect_by_data(g->entry, g);
	gtk_drag_dest_unset(g->area);
	if (g->changed_id)
		g_source_remove(g->changed_id);
	if (g->rename_timer)
		g_source_remove(g->rename_timer);
	grid_set_model(g, NULL);
	g_clear_pointer(&g->rows, g_ptr_array_unref);
	if (g->sects)
		g_array_unref(g->sects);
	g_clear_object(&g->layout);
	g_clear_object(&g->head_layout);
	g_clear_pointer(&g->band_base, g_hash_table_destroy);
	g_free(g);
}
