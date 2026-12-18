/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The reader, as Catalina's Books': a book's pages (two side by side when the window is
 * wide, or one long scrolling column), its title along the top; Contents, the look (Aa:
 * text size, White, Sepia, Gray or Night, the font, justified text, scrolling) and
 * bookmarks in the toolbar. Click or press the arrow keys (or the space bar) to turn
 * the page. Where you are is kept, and so is how far through the book.
 *
 * A book opens at the page you left it at as soon as that chapter is laid out that far;
 * the rest of the book is laid out a page at a time while nothing else is happening,
 * and then the pages are numbered. */
#include "books.h"
#include "g4frame.h"
#include <math.h>
#include <string.h>

#define TOP 46          /* above the text: the chapter's name */
#define BOTTOM 42       /* below it: the page number */
#define SIDE 48         /* either side of a page */
#define GUTTER 56       /* between two pages */

typedef struct {
	GtkWidget *win, *title, *area, *mark_btn, *mark_glyph, *look_pop, *theme_dots[N_THEMES], *size_label;
	EBook *b;
	Layouter *l;
	char *key;
	int chapter, page;      /* the page showing (the left-hand one) */
	gboolean two;
	int tw, th;             /* the text's box on a page */
	double scroll;          /* the scrolling view: how far down the chapter */
	GArray *marks;          /* Place */
	guint step_id;
	int turns;
	double wheel;
} Reader;

static GList *readers;

static gboolean cmd(GdkModifierType m)
{
	return (m & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)) != 0;
}

/* ---- Where we are ---- */

static Place here(Reader *r)
{
	return lay_page_place(r->l, r->chapter, r->page);
}

static void save_place(Reader *r)
{
	Place p = here(r);
	state_set_place(r->key, p, lay_progress(r->l, p));
	library_refresh();
}

static void sync_mark(Reader *r);

static void went(Reader *r)
{
	save_place(r);       /* (each turn: a few hundred bytes, and nothing lost if the session ends) */
	sync_mark(r);
	gtk_widget_queue_draw(r->area);
}

static void go_place(Reader *r, Place p)
{
	r->chapter = CLAMP(p.chapter, 0, MAX(0, (int)r->b->spine->len - 1));
	r->page = lay_page_of(r->l, (Place){r->chapter, p.block, p.offset});
	if (r->two && r->page % 2)       /* (a spread starts on its left-hand page) */
		r->page--;
	r->scroll = r->page * (double)r->th;
	went(r);
}

/* The page after (chapter, page), across chapters: FALSE at the end of the book. */
static gboolean next_page(Reader *r, int *chapter, int *page)
{
	if (lay_has_page(r->l, *chapter, *page + 1)) {
		(*page)++;
		return TRUE;
	}
	for (int c = *chapter + 1; c < (int)r->b->spine->len; c++)
		if (lay_has_page(r->l, c, 0)) {
			*chapter = c;
			*page = 0;
			return TRUE;
		}
	return FALSE;
}

static gboolean prev_page(Reader *r, int *chapter, int *page)
{
	if (*page > 0) {
		(*page)--;
		return TRUE;
	}
	for (int c = *chapter - 1; c >= 0; c--) {
		int n = lay_pages(r->l, c);
		if (n > 0) {
			*chapter = c;
			*page = n - 1;
			return TRUE;
		}
	}
	return FALSE;
}

static void turn(Reader *r, int dir)
{
	int c = r->chapter, p = r->page, steps = r->two ? 2 : 1;
	gboolean moved = FALSE;
	for (int i = 0; i < steps; i++)
		moved |= dir > 0 ? next_page(r, &c, &p) : prev_page(r, &c, &p);
	if (!moved)
		return;
	/* (two pages: a new chapter starts a spread of its own) */
	if (r->two && dir > 0 && c != r->chapter && p > 0)
		p = 0;
	r->chapter = c;
	r->page = p;
	r->scroll = p * (double)r->th;
	went(r);
}

/* ---- Laying the rest out, a page at a time, while nothing else is happening ---- */

static gboolean step(gpointer p)
{
	Reader *r = p;
	if (lay_step(r->l))
		return G_SOURCE_CONTINUE;
	r->step_id = 0;
	gtk_widget_queue_draw(r->area);    /* the page numbers, now they're known */
	return G_SOURCE_REMOVE;
}

static void lay_rest(Reader *r)
{
	if (!r->step_id)
		r->step_id = g_idle_add_full(G_PRIORITY_LOW, step, r, NULL);
}

/* ---- The page's box, from the window's size ---- */

/* keep: the place to stay at (taken before the look changed), or NULL: where we are. */
static void fit(Reader *r, const Place *keep)
{
	int W = gtk_widget_get_allocated_width(r->area), H = gtk_widget_get_allocated_height(r->area);
	if (W <= 1 || H <= 1)
		return;
	gboolean two = !state_scrolling() && W >= 880;
	int tw = two ? (W - 2 * SIDE - GUTTER) / 2 : MIN(W - 2 * SIDE, 640), th = H - TOP - BOTTOM;
	gboolean same = tw == r->tw && th == r->th && two == r->two;
	if (same && !keep)
		return;
	gboolean first = !r->tw;
	Place p = keep ? *keep : first ? (Place){0, 0, 0} : here(r);
	r->two = two;
	r->tw = tw;
	r->th = th;
	lay_set_page(r->l, tw, th);
	if (first && !keep) {
		Place saved;
		if (state_place(r->key, &saved))
			p = saved;
		else {   /* a book never opened: its first chapter with words, past a cover page */
			p.chapter = 0;
			while (p.chapter < (int)r->b->spine->len - 1 && !lay_has_page(r->l, p.chapter, 1) && p.chapter < 3)
				p.chapter++;
		}
	}
	go_place(r, p);
	lay_rest(r);
}

static void on_size(GtkWidget *w, GdkRectangle *a, Reader *r)
{
	(void)w;
	(void)a;
	fit(r, NULL);
}

/* ---- Drawing ---- */

static void draw_text(cairo_t *cr, PangoLayout *pl, const char *text, double x, double y, double w, double alpha, const double fg[3])
{
	pango_layout_set_text(pl, text, -1);
	pango_layout_set_width(pl, (int)(w * PANGO_SCALE));
	pango_layout_set_ellipsize(pl, PANGO_ELLIPSIZE_END);
	pango_layout_set_alignment(pl, PANGO_ALIGN_CENTER);
	cairo_set_source_rgba(cr, fg[0], fg[1], fg[2], alpha);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, pl);
}

static void draw_one(Reader *r, cairo_t *cr, PangoLayout *small, int chapter, int page, double x, double H, const double fg[3])
{
	lay_draw_page(r->l, cr, chapter, page, x, TOP);
	draw_text(cr, small, lay_section_title(r->l, lay_page_place(r->l, chapter, page)), x, 18, r->tw, .45, fg);
	int first = lay_first_page(r->l, chapter);
	if (first >= 0) {
		char n[32];
		snprintf(n, sizeof n, "%d", first + page + 1);
		draw_text(cr, small, n, x, H - BOTTOM + 14, r->tw, .45, fg);
	}
}

static gboolean draw_pages(GtkWidget *a, cairo_t *cr, Reader *r)
{
	int W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a);
	double bg[3], fg[3];
	lay_theme_colours(state_look()->theme, bg, fg);
	cairo_set_source_rgb(cr, bg[0], bg[1], bg[2]);
	cairo_paint(cr);
	if (!r->tw)
		return TRUE;
	PangoLayout *small = gtk_widget_create_pango_layout(a, NULL);
	PangoFontDescription *fd = pango_font_description_from_string("Inter 11px");
	pango_layout_set_font_description(small, fd);
	pango_font_description_free(fd);
	if (state_scrolling()) {
		/* One long column: the chapter's pages one after another. */
		double x = (W - r->tw) / 2.0;
		int first = (int)(r->scroll / r->th);
		cairo_save(cr);
		cairo_rectangle(cr, 0, TOP - 6, W, H - TOP + 6);
		cairo_clip(cr);
		for (int pg = first; pg <= first + 2 && lay_has_page(r->l, r->chapter, pg); pg++)
			lay_draw_page(r->l, cr, r->chapter, pg, x, TOP + pg * (double)r->th - r->scroll);
		cairo_restore(cr);
		draw_text(cr, small, lay_section_title(r->l, here(r)), x, 18, r->tw, .45, fg);
	} else if (r->two) {
		double x1 = SIDE, x2 = SIDE + r->tw + GUTTER;
		draw_one(r, cr, small, r->chapter, r->page, x1, H, fg);
		int c = r->chapter, p = r->page;
		if (next_page(r, &c, &p) && c == r->chapter)
			draw_one(r, cr, small, c, p, x2, H, fg);
		/* The fold between the pages */
		cairo_pattern_t *g = cairo_pattern_create_linear(W / 2.0 - 14, 0, W / 2.0 + 14, 0);
		cairo_pattern_add_color_stop_rgba(g, 0, 0, 0, 0, 0);
		cairo_pattern_add_color_stop_rgba(g, .5, 0, 0, 0, .07);
		cairo_pattern_add_color_stop_rgba(g, 1, 0, 0, 0, 0);
		cairo_set_source(cr, g);
		cairo_rectangle(cr, W / 2.0 - 14, 0, 28, H);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
	} else
		draw_one(r, cr, small, r->chapter, r->page, (W - r->tw) / 2.0, H, fg);
	g_object_unref(small);
	return TRUE;
}

static gboolean on_draw(GtkWidget *a, cairo_t *cr, Reader *r)
{
	draw_pages(a, cr, r);
	static gboolean told;
	if (r->tw && !told && g_getenv("G4_BOOKS_TIMING")) {
		told = TRUE;      /* (from the program's start to its first page drawn) */
		g_printerr("first page: %.0f ms\n", (g_get_monotonic_time() - started) / 1000.0);
	}
	return TRUE;
}

/* ---- Turning: clicks, keys, the wheel ---- */

static gboolean on_press(GtkWidget *a, GdkEventButton *e, Reader *r)
{
	gtk_widget_grab_focus(a);
	if (e->button != 1 || e->type != GDK_BUTTON_PRESS || state_scrolling())
		return FALSE;
	int W = gtk_widget_get_allocated_width(a);
	if (e->x < W * .3)
		turn(r, -1);
	else if (e->x > W * .7)
		turn(r, 1);
	return TRUE;
}

static void scroll_by(Reader *r, double dy)
{
	int pages = lay_pages(r->l, r->chapter);
	double max = MAX(0, pages * (double)r->th - r->th * .9);
	r->scroll += dy;
	if (r->scroll > max && r->chapter + 1 < (int)r->b->spine->len) {   /* on into the next chapter */
		r->chapter++;
		r->scroll = 0;
	} else if (r->scroll < 0 && r->chapter > 0) {                     /* back into the last one */
		r->chapter--;
		r->scroll = MAX(0, lay_pages(r->l, r->chapter) * (double)r->th - r->th);
	}
	r->scroll = CLAMP(r->scroll, 0, MAX(0, lay_pages(r->l, r->chapter) * (double)r->th - r->th * .9));
	r->page = (int)(r->scroll / r->th);
	went(r);
}

static gboolean on_scroll(GtkWidget *a, GdkEventScroll *e, Reader *r)
{
	(void)a;
	double dy = 0;
	if (e->direction == GDK_SCROLL_UP)
		dy = -1;
	else if (e->direction == GDK_SCROLL_DOWN)
		dy = 1;
	else if (e->direction == GDK_SCROLL_SMOOTH)
		gdk_event_get_scroll_deltas((GdkEvent *)e, NULL, &dy);
	if (state_scrolling()) {
		scroll_by(r, dy * 60);
		return TRUE;
	}
	r->wheel += dy;
	if (fabs(r->wheel) >= 1) {
		turn(r, r->wheel > 0 ? 1 : -1);
		r->wheel = 0;
	}
	return TRUE;
}

static void set_size(Reader *r, int d);
static void toggle_mark(Reader *r);

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Reader *r)
{
	(void)w;
	gboolean scrolling = state_scrolling();
	if (cmd(e->state)) {
		switch (e->keyval) {
		case GDK_KEY_plus:
		case GDK_KEY_equal:
			set_size(r, 2);
			return TRUE;
		case GDK_KEY_minus:
			set_size(r, -2);
			return TRUE;
		case GDK_KEY_d:
			toggle_mark(r);
			return TRUE;
		case GDK_KEY_w:
			gtk_widget_destroy(r->win);
			return TRUE;
		case GDK_KEY_l:
			library_show();
			return TRUE;
		}
		return FALSE;
	}
	switch (e->keyval) {
	case GDK_KEY_Right:
	case GDK_KEY_Page_Down:
	case GDK_KEY_space:
		if (scrolling)
			scroll_by(r, e->keyval == GDK_KEY_Right ? 40 : r->th * .9);
		else
			turn(r, 1);
		return TRUE;
	case GDK_KEY_Down:
		if (scrolling)
			scroll_by(r, 40);
		else
			turn(r, 1);
		return TRUE;
	case GDK_KEY_Left:
	case GDK_KEY_Page_Up:
	case GDK_KEY_BackSpace:
		if (scrolling)
			scroll_by(r, e->keyval == GDK_KEY_Left ? -40 : -r->th * .9);
		else
			turn(r, -1);
		return TRUE;
	case GDK_KEY_Up:
		if (scrolling)
			scroll_by(r, -40);
		else
			turn(r, -1);
		return TRUE;
	case GDK_KEY_Home:
		go_place(r, (Place){0, 0, 0});
		return TRUE;
	}
	return FALSE;
}

/* ---- Bookmarks ---- */

static int mark_here(Reader *r)
{
	for (guint i = 0; i < r->marks->len; i++) {
		Place *m = &g_array_index(r->marks, Place, i);
		if (m->chapter == r->chapter) {
			int p = lay_page_of(r->l, *m);
			if (p == r->page || (r->two && p == r->page + 1))
				return (int)i;
		}
	}
	return -1;
}

static void sync_mark(Reader *r)
{
	gboolean on = mark_here(r) >= 0;
	GAction *a = g_action_map_lookup_action(G_ACTION_MAP(r->win), "bookmark");   /* (Go > Bookmark's tick) */
	if (a)
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(on));
	g_object_set_data(G_OBJECT(r->mark_glyph), "on", GINT_TO_POINTER(on));
	gtk_widget_queue_draw(r->mark_glyph);
	gtk_widget_set_tooltip_text(r->mark_btn, on ? "Remove Bookmark (Command-D)" : "Add Bookmark (Command-D)");
}

static void toggle_mark(Reader *r)
{
	int i = mark_here(r);
	if (i >= 0)
		g_array_remove_index(r->marks, i);
	else {
		Place p = here(r);
		g_array_append_val(r->marks, p);
	}
	state_set_bookmarks(r->key, r->marks);
	sync_mark(r);
}

static void on_mark(GtkButton *b, Reader *r)
{
	(void)b;
	toggle_mark(r);
}

static void on_mark_row(GtkListBox *lb, GtkListBoxRow *row, Reader *r)
{
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "i"));
	if (i >= 0 && i < (int)r->marks->len)
		go_place(r, g_array_index(r->marks, Place, i));
	gtk_popover_popdown(GTK_POPOVER(gtk_widget_get_ancestor(GTK_WIDGET(lb), GTK_TYPE_POPOVER)));
}

static GtkWidget *row_label(const char *text, const char *note, int level)
{
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 40);
	gtk_box_pack_start(GTK_BOX(b), l, TRUE, TRUE, 0);
	if (note) {
		GtkWidget *n = gtk_label_new(note);
		add_class(n, "muted");
		gtk_box_pack_end(GTK_BOX(b), n, FALSE, FALSE, 0);
	}
	add_class(b, "toc-row");
	if (level)
		add_class(b, level == 1 ? "level1" : "level2");
	return b;
}

static void on_marks(GtkButton *btn, Reader *r)
{
	GtkWidget *pop = gtk_popover_new(GTK_WIDGET(btn));
	GtkWidget *lb = gtk_list_box_new();
	if (!r->marks->len) {
		GtkWidget *none = gtk_label_new("No bookmarks. Command-D marks this page.");
		add_class(none, "muted");
		gtk_widget_set_margin_start(none, 14);
		gtk_widget_set_margin_end(none, 14);
		gtk_widget_set_margin_top(none, 10);
		gtk_widget_set_margin_bottom(none, 10);
		gtk_container_add(GTK_CONTAINER(pop), none);
	} else {
		for (guint i = 0; i < r->marks->len; i++) {
			Place *m = &g_array_index(r->marks, Place, i);
			int first = lay_first_page(r->l, m->chapter);
			char *note = first >= 0 ? g_strdup_printf("Page %d", first + lay_page_of(r->l, *m) + 1) : NULL;
			GtkWidget *row = gtk_list_box_row_new();
			gtk_container_add(GTK_CONTAINER(row), row_label(lay_section_title(r->l, *m), note, 0));
			g_object_set_data(G_OBJECT(row), "i", GINT_TO_POINTER(i));
			gtk_list_box_insert(GTK_LIST_BOX(lb), row, -1);
			g_free(note);
		}
		gtk_list_box_set_selection_mode(GTK_LIST_BOX(lb), GTK_SELECTION_NONE);
		g_signal_connect(lb, "row-activated", G_CALLBACK(on_mark_row), r);
		gtk_container_add(GTK_CONTAINER(pop), lb);
	}
	gtk_widget_show_all(pop);
	gtk_popover_popup(GTK_POPOVER(pop));
}

/* ---- Contents ---- */

static void on_toc_row(GtkListBox *lb, GtkListBoxRow *row, Reader *r)
{
	TocEntry *t = g_object_get_data(G_OBJECT(row), "toc");
	int block = 0, c = t ? lay_chapter_of(r->l, t->href, &block) : -1;
	if (c >= 0)
		go_place(r, (Place){c, block, 0});
	gtk_popover_popdown(GTK_POPOVER(gtk_widget_get_ancestor(GTK_WIDGET(lb), GTK_TYPE_POPOVER)));
}

static void on_contents(GtkButton *btn, Reader *r)
{
	GtkWidget *pop = gtk_popover_new(GTK_WIDGET(btn));
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sw), TRUE);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), 460);
	gtk_widget_set_size_request(sw, 340, -1);
	GtkWidget *lb = gtk_list_box_new();
	GtkListBoxRow *current = NULL;
	for (guint i = 0; i < r->b->toc->len; i++) {
		TocEntry *t = r->b->toc->pdata[i];
		int block = 0, c = lay_chapter_of(r->l, t->href, &block);
		int first = c >= 0 ? lay_first_page(r->l, c) : -1, pg = c >= 0 ? lay_page_of(r->l, (Place){c, block, 0}) : 0;
		char *note = first >= 0 ? g_strdup_printf("%d", first + pg + 1) : NULL;
		GtkWidget *row = gtk_list_box_row_new();
		gtk_container_add(GTK_CONTAINER(row), row_label(t->title, note, MIN(t->level, 2)));
		g_object_set_data(G_OBJECT(row), "toc", t);
		gtk_list_box_insert(GTK_LIST_BOX(lb), row, -1);
		if (c >= 0 && (c < r->chapter || (c == r->chapter && pg <= r->page + (r->two ? 1 : 0))))
			current = GTK_LIST_BOX_ROW(row);   /* (the last entry at or before the page showing) */
		g_free(note);
	}
	if (!r->b->toc->len) {
		GtkWidget *row = gtk_list_box_row_new();
		gtk_container_add(GTK_CONTAINER(row), row_label("This book has no table of contents.", NULL, 0));
		gtk_list_box_insert(GTK_LIST_BOX(lb), row, -1);
	}
	if (current)
		gtk_list_box_select_row(GTK_LIST_BOX(lb), current);
	g_signal_connect(lb, "row-activated", G_CALLBACK(on_toc_row), r);
	gtk_container_add(GTK_CONTAINER(sw), lb);
	gtk_container_add(GTK_CONTAINER(pop), sw);
	gtk_widget_show_all(pop);
	gtk_popover_popup(GTK_POPOVER(pop));
}

/* ---- The look (Aa) ---- */

static void relook_all(void)
{
	for (GList *l = readers; l; l = l->next) {
		Reader *r = l->data;
		Place p = here(r);          /* (taken before the pages change) */
		lay_set_look(r->l, state_look());
		fit(r, &p);                 /* laid out again: one page or two, at the same place */
		gtk_widget_queue_draw(r->area);
	}
	state_look_changed();
}

static void set_size(Reader *r, int d)
{
	(void)r;
	Look *lk = state_look();
	lk->size = CLAMP(lk->size + d, 12, 36);
	relook_all();
}

static void on_smaller(GtkButton *b, Reader *r)
{
	(void)b;
	set_size(r, -2);
}

static void on_bigger(GtkButton *b, Reader *r)
{
	(void)b;
	set_size(r, 2);
}

static void on_theme(GtkToggleButton *b, Reader *r)
{
	if (!gtk_toggle_button_get_active(b))
		return;
	int t = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "theme"));
	for (int i = 0; i < N_THEMES; i++)
		if (r->theme_dots[i] && i != t)
			gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->theme_dots[i]), FALSE);
	state_look()->theme = t;
	state_look_changed();
	for (GList *l = readers; l; l = l->next) {
		lay_set_theme(((Reader *)l->data)->l, t);
		gtk_widget_queue_draw(((Reader *)l->data)->area);
	}
}

static void on_font(GtkToggleButton *b, Reader *r)
{
	(void)r;
	if (!gtk_toggle_button_get_active(b))
		return;
	Look *lk = state_look();
	g_free(lk->font);
	lk->font = g_strdup(g_object_get_data(G_OBJECT(b), "font"));
	relook_all();
}

static void on_justify(GtkToggleButton *b, Reader *r)
{
	(void)r;
	state_look()->justify = gtk_toggle_button_get_active(b);
	relook_all();
}

static void on_scrolling(GtkToggleButton *b, Reader *r)
{
	(void)r;
	state_set_scrolling(gtk_toggle_button_get_active(b));
	relook_all();
}

static void on_look(GtkButton *btn, Reader *r)
{
	GtkWidget *pop = gtk_popover_new(GTK_WIDGET(btn));
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_set_margin_start(b, 14);
	gtk_widget_set_margin_end(b, 14);
	gtk_widget_set_margin_top(b, 12);
	gtk_widget_set_margin_bottom(b, 12);
	GtkWidget *sizes = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(sizes, "linked");
	GtkWidget *small = gtk_button_new_with_label("A"), *big = gtk_button_new_with_label("A");
	add_class(small, "size-button");
	add_class(big, "size-button");
	add_class(big, "big");
	gtk_widget_set_tooltip_text(small, "Smaller (Command-minus)");
	gtk_widget_set_tooltip_text(big, "Bigger (Command-plus)");
	g_signal_connect(small, "clicked", G_CALLBACK(on_smaller), r);
	g_signal_connect(big, "clicked", G_CALLBACK(on_bigger), r);
	gtk_box_pack_start(GTK_BOX(sizes), small, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(sizes), big, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(b), sizes, FALSE, FALSE, 0);
	GtkWidget *dots = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	gtk_widget_set_halign(dots, GTK_ALIGN_CENTER);
	static const char *const tcls[N_THEMES] = {"theme-white", "theme-sepia", "theme-gray", "theme-night"};
	static const char *const tnames[N_THEMES] = {"White", "Sepia", "Gray", "Night"};
	for (int i = 0; i < N_THEMES; i++) {
		GtkWidget *d = gtk_toggle_button_new();
		add_class(d, "theme-dot");
		add_class(d, tcls[i]);
		gtk_widget_set_tooltip_text(d, tnames[i]);
		g_object_set_data(G_OBJECT(d), "theme", GINT_TO_POINTER(i));
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d), state_look()->theme == i);
		g_signal_connect(d, "toggled", G_CALLBACK(on_theme), r);
		r->theme_dots[i] = d;
		gtk_box_pack_start(GTK_BOX(dots), d, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(b), dots, FALSE, FALSE, 2);
	gtk_box_pack_start(GTK_BOX(b), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
	static const char *const fonts[] = {"P052", "C059", "Nimbus Roman", "DejaVu Serif", "Inter"};
	static const char *const names[] = {"Palatino", "Century Schoolbook", "Times", "DejaVu Serif", "Inter"};
	GSList *group = NULL;
	for (guint i = 0; i < G_N_ELEMENTS(fonts); i++) {
		GtkWidget *f = gtk_radio_button_new_with_label(group, names[i]);
		group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(f));
		/* each name in its own face */
		PangoAttrList *al = pango_attr_list_new();
		pango_attr_list_insert(al, pango_attr_family_new(fonts[i]));
		pango_attr_list_insert(al, pango_attr_size_new_absolute(15 * PANGO_SCALE));
		gtk_label_set_attributes(GTK_LABEL(gtk_bin_get_child(GTK_BIN(f))), al);
		pango_attr_list_unref(al);
		g_object_set_data(G_OBJECT(f), "font", (gpointer)fonts[i]);
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(f), !g_strcmp0(state_look()->font, fonts[i]));
		g_signal_connect(f, "toggled", G_CALLBACK(on_font), r);
		gtk_box_pack_start(GTK_BOX(b), f, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(b), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
	GtkWidget *j = gtk_check_button_new_with_label("Justified text");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(j), state_look()->justify);
	g_signal_connect(j, "toggled", G_CALLBACK(on_justify), r);
	gtk_box_pack_start(GTK_BOX(b), j, FALSE, FALSE, 0);
	GtkWidget *sv = gtk_check_button_new_with_label("Scrolling View");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(sv), state_scrolling());
	g_signal_connect(sv, "toggled", G_CALLBACK(on_scrolling), r);
	gtk_box_pack_start(GTK_BOX(b), sv, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(pop), b);
	g_signal_connect_swapped(pop, "closed", G_CALLBACK(gtk_widget_destroy), pop);
	gtk_widget_show_all(pop);
	gtk_popover_popup(GTK_POPOVER(pop));
	g_signal_connect(pop, "destroy", G_CALLBACK(gtk_widget_destroyed), &r->look_pop);
	r->look_pop = pop;
}

/* ---- The window ---- */

static void on_destroy(GtkWidget *w, Reader *r)
{
	(void)w;
	save_place(r);
	if (r->step_id)
		g_source_remove(r->step_id);
	readers = g_list_remove(readers, r);
	lay_free(r->l);
	epub_free(r->b);
	g_array_unref(r->marks);
	g_free(r->key);
	g_free(r);
}

/* The menu bar's menus' actions for this book's window (win.*: library.c has the menus) */
static void r_close(GSimpleAction *a, GVariant *v, gpointer r) { (void)a; (void)v; gtk_widget_destroy(((Reader *)r)->win); }
static void r_bigger(GSimpleAction *a, GVariant *v, gpointer r) { (void)a; (void)v; set_size(r, 2); }
static void r_smaller(GSimpleAction *a, GVariant *v, gpointer r) { (void)a; (void)v; set_size(r, -2); }
static void r_mark(GSimpleAction *a, GVariant *v, gpointer r) { (void)a; (void)v; toggle_mark(r); }
static void r_beginning(GSimpleAction *a, GVariant *v, gpointer r) { (void)a; (void)v; go_place(r, (Place){0, 0, 0}); }

/* A page on or back, as the arrow keys do (in Scrolling View, a screenful) */
static void r_page(GSimpleAction *a, GVariant *v, gpointer data)
{
	(void)v;
	Reader *r = data;
	int dir = !strcmp(g_action_get_name(G_ACTION(a)), "next-page") ? 1 : -1;
	if (state_scrolling())
		scroll_by(r, dir * r->th * .9);
	else
		turn(r, dir);
}

static void reader_actions_add(Reader *r)
{
	static const GActionEntry actions[] = {
		{"close", r_close, NULL, NULL, NULL, {0}}, {"bigger", r_bigger, NULL, NULL, NULL, {0}},
		{"smaller", r_smaller, NULL, NULL, NULL, {0}}, {"next-page", r_page, NULL, NULL, NULL, {0}},
		{"previous-page", r_page, NULL, NULL, NULL, {0}}, {"beginning", r_beginning, NULL, NULL, NULL, {0}},
		{"bookmark", NULL, NULL, "false", r_mark, {0}},
	};
	g_action_map_add_action_entries(G_ACTION_MAP(r->win), actions, G_N_ELEMENTS(actions), r);
}

static void on_library(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	library_show();
}

static GtkWidget *tool(const char *glyph, const char *tip, GCallback cb, Reader *r, GtkWidget **g)
{
	GtkWidget *b = gtk_button_new();
	GtkWidget *gl = glyph_new(glyph, 16);
	gtk_container_add(GTK_CONTAINER(b), gl);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	g_signal_connect(b, "clicked", cb, r);
	if (g)
		*g = gl;
	return b;
}

void reader_open(const char *path)
{
	for (GList *l = readers; l; l = l->next) {
		Reader *r = l->data;
		if (!strcmp(r->b->path, path)) {
			gtk_window_present(GTK_WINDOW(r->win));
			return;
		}
	}
	GError *err = NULL;
	EBook *b = epub_open(path, TRUE, &err);
	if (!b) {
		GtkWidget *d = gtk_message_dialog_new(NULL, 0, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK, "The book couldn’t be opened.");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", err ? err->message : path);
		gtk_dialog_run(GTK_DIALOG(d));
		gtk_widget_destroy(d);
		g_clear_error(&err);
		return;
	}
	Reader *r = g_new0(Reader, 1);
	r->b = b;
	r->key = book_key(path, b);
	r->marks = state_bookmarks(r->key);
	r->win = gtk_application_window_new(app);
	reader_actions_add(r);
	add_class(r->win, "g4-books");
	gtk_window_set_title(GTK_WINDOW(r->win), b->title);
	gtk_window_set_default_size(GTK_WINDOW(r->win), 980, 660);
	g_signal_connect(r->win, "destroy", G_CALLBACK(on_destroy), r);
	g_signal_connect(r->win, "key-press-event", G_CALLBACK(on_key), r);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(r->win), v);
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	add_class(bar, "g4-toolbar");
	/* (room for the lights: no title bar, they sit at this row's left, the book's title in the middle; g4frame.h) */
	GtkWidget *lights = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_size_request(lights, 62, -1);
	gtk_box_pack_start(GTK_BOX(bar), lights, FALSE, FALSE, 0);
	GtkWidget *title = gtk_label_new(b->title);
	gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(title), 40);
	add_class(title, "title");
	gtk_box_set_center_widget(GTK_BOX(bar), title);
	gtk_box_pack_start(GTK_BOX(v), bar, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), tool("library", "Library (Command-L)", G_CALLBACK(on_library), r, NULL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), tool("contents", "Table of Contents", G_CALLBACK(on_contents), r, NULL), FALSE, FALSE, 0);
	GtkWidget *aa = gtk_button_new_with_label("Aa");
	gtk_widget_set_tooltip_text(aa, "Appearance: size, theme, font");
	gtk_widget_set_focus_on_click(aa, FALSE);
	g_signal_connect(aa, "clicked", G_CALLBACK(on_look), r);
	GtkWidget *marks = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(marks, "linked");
	r->mark_btn = tool("bookmark", "Add Bookmark (Command-D)", G_CALLBACK(on_mark), r, &r->mark_glyph);
	gtk_box_pack_start(GTK_BOX(marks), r->mark_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(marks), tool("down", "Bookmarks", G_CALLBACK(on_marks), r, NULL), FALSE, FALSE, 0);
	gtk_widget_set_valign(marks, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(aa, GTK_ALIGN_CENTER);
	gtk_box_pack_end(GTK_BOX(bar), marks, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bar), aa, FALSE, FALSE, 0);
	r->area = gtk_drawing_area_new();
	gtk_widget_set_can_focus(r->area, TRUE);
	gtk_widget_add_events(r->area, GDK_BUTTON_PRESS_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
	g_signal_connect(r->area, "draw", G_CALLBACK(on_draw), r);
	g_signal_connect(r->area, "size-allocate", G_CALLBACK(on_size), r);
	g_signal_connect(r->area, "button-press-event", G_CALLBACK(on_press), r);
	g_signal_connect(r->area, "scroll-event", G_CALLBACK(on_scroll), r);
	gtk_box_pack_start(GTK_BOX(v), r->area, TRUE, TRUE, 0);
	PangoContext *ctx = gtk_widget_get_pango_context(r->area);
	r->l = lay_new(b, ctx);
	lay_set_look(r->l, state_look());
	readers = g_list_prepend(readers, r);
	g4_frame_integrate(GTK_WINDOW(r->win), bar, 38);
	gtk_widget_show_all(r->win);
	gtk_widget_grab_focus(r->area);
}

void reader_close_all(void)
{
	while (readers)
		gtk_widget_destroy(((Reader *)readers->data)->win);
}
