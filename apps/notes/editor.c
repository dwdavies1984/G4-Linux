/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The note itself: a text view that knows titles, headings, lists and checklists, bold
 * and italic, and pictures, and keeps them in a small XML of its own:
 *
 *   <note><p s="title">Shopping</p><p s="check" d="1">Milk <r f="b">today</r></p>
 *   <p s="bullet" l="1">…</p><p><img src="ab12.jpg"/></p>
 *   <p><table><tr><td>Flour</td><td>500 g</td></tr>…</table></p></note>
 *
 * Each line (paragraph) has one style, kept as a tag on every character of it, its
 * newline too, so the view lays it out (size, weight, how far in). Bullets, numbers
 * and the round checkboxes aren't text: they're drawn in the space a list leaves on
 * the left, so the words copy, search and export cleanly. An empty last line has no
 * character to carry a tag, so its style is kept aside (the "tail"). A table is a
 * grid of cells (words only) on a line of its own, in the text where it stands.
 *
 * Undo keeps whole copies of the note (small, and quick to make) at the start of
 * each burst of typing and before each change of style. */
#include "notes.h"

#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN 22               /* the note's sides */
#define INDENT 24               /* each step of a list in */
#define VIEW_MAX 380            /* pictures are shown at most this big */
#define UNDO_MAX 200

typedef struct {
	Para p;
	int level;              /* lists: 0 to 3 */
	gboolean done;          /* checklists: ticked */
} Style;

typedef struct {
	char *xml;
	int cursor;
} Snap;

typedef struct {
	GtkTextView parent;
	GtkTextBuffer *buf;
	GtkTextTag *para[P_COUNT], *level[4], *done, *inl[4];
	int typing;                     /* F_*: how what's typed next looks */
	Style tail;                     /* an empty last line's style */
	gboolean loading;
	/* The change being made: the lines it touched, and the style of the first. */
	gboolean pending;
	GtkTextMark *pend_start, *pend_end;
	Style src;
	/* Undo and redo: Snap*, newest at the head. */
	GQueue undo, redo;
	gint64 last_edit;
	gboolean burst;                 /* typing that one undo takes back together */
} NotesView;

typedef struct {
	GtkTextViewClass parent_class;
} NotesViewClass;

G_DEFINE_TYPE(NotesView, notes_view, GTK_TYPE_TEXT_VIEW)

#define NV(w) ((NotesView *)(w))

static const char *para_names[P_COUNT] = {
	"body", "title", "heading", "subheading", "mono", "bullet", "dash", "number", "check",
};
static const char inl_letters[4] = {'b', 'i', 'u', 's'};

static GHashTable *picture_cache;       /* name -> GdkPixbuf, as shown */

/* ---- Lines and their styles ---- */

static int last_line(NotesView *v) { return gtk_text_buffer_get_line_count(v->buf) - 1; }

/* A line, from its start to the start of the next (its newline included). */
static void line_range(NotesView *v, int line, GtkTextIter *s, GtkTextIter *e)
{
	gtk_text_buffer_get_iter_at_line(v->buf, s, line);
	if (line >= last_line(v))
		gtk_text_buffer_get_end_iter(v->buf, e);
	else
		gtk_text_buffer_get_iter_at_line(v->buf, e, line + 1);
}

static Style style_at(NotesView *v, const GtkTextIter *it)
{
	Style s = {P_BODY, 0, FALSE};
	for (int p = P_TITLE; p < P_COUNT; p++)
		if (gtk_text_iter_has_tag(it, v->para[p])) {
			s.p = p;
			break;
		}
	if (P_IS_LIST(s.p)) {
		for (int l = 1; l < 4; l++)
			if (gtk_text_iter_has_tag(it, v->level[l]))
				s.level = l;
		s.done = s.p == P_CHECK && gtk_text_iter_has_tag(it, v->done);
	}
	return s;
}

static Style line_style(NotesView *v, int line)
{
	GtkTextIter s, e;
	line_range(v, line, &s, &e);
	if (gtk_text_iter_equal(&s, &e))
		return v->tail;
	return style_at(v, &s);
}

/* How far in a line's words start. */
static int text_left(Style s) { return MARGIN + (P_IS_LIST(s.p) ? INDENT * (s.level + 1) : 0); }

static void set_tail(NotesView *v, Style s)
{
	v->tail = s;
	/* The empty last line has no tags: the view's own margin is its margin (every
	 * other line has a tag that sets one). */
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(v), text_left(s));
}

static void apply_style(NotesView *v, int line, Style s)
{
	GtkTextIter a, b;
	line_range(v, line, &a, &b);
	if (gtk_text_iter_equal(&a, &b)) {
		set_tail(v, s);
		return;
	}
	for (int p = 0; p < P_COUNT; p++)
		gtk_text_buffer_remove_tag(v->buf, v->para[p], &a, &b);
	for (int l = 1; l < 4; l++)
		gtk_text_buffer_remove_tag(v->buf, v->level[l], &a, &b);
	gtk_text_buffer_remove_tag(v->buf, v->done, &a, &b);
	gtk_text_buffer_apply_tag(v->buf, v->para[s.p], &a, &b);
	if (P_IS_LIST(s.p) && s.level > 0)
		gtk_text_buffer_apply_tag(v->buf, v->level[MIN(s.level, 3)], &a, &b);
	if (s.p == P_CHECK && s.done)
		gtk_text_buffer_apply_tag(v->buf, v->done, &a, &b);
	gtk_widget_queue_draw(GTK_WIDGET(v));
}

static int flags_at(NotesView *v, const GtkTextIter *it)
{
	int f = 0;
	for (int i = 0; i < 4; i++)
		if (gtk_text_iter_has_tag(it, v->inl[i]))
			f |= 1 << i;
	return f;
}

static void apply_flags(NotesView *v, GtkTextIter *a, GtkTextIter *b, int flags)
{
	for (int i = 0; i < 4; i++) {
		if (flags & (1 << i))
			gtk_text_buffer_apply_tag(v->buf, v->inl[i], a, b);
		else
			gtk_text_buffer_remove_tag(v->buf, v->inl[i], a, b);
	}
}

static gboolean line_is_empty(NotesView *v, int line)
{
	GtkTextIter s;
	gtk_text_buffer_get_iter_at_line(v->buf, &s, line);
	return gtk_text_iter_ends_line(&s);
}

/* The lines the selection (or the cursor) is on. */
static void selected_lines(NotesView *v, int *first, int *last)
{
	GtkTextIter a, b;
	gtk_text_buffer_get_selection_bounds(v->buf, &a, &b);
	*first = gtk_text_iter_get_line(&a);
	*last = gtk_text_iter_get_line(&b);
	/* A selection ending at the very start of a line doesn't take that line in. */
	if (*last > *first && gtk_text_iter_starts_line(&b))
		(*last)--;
}

/* ---- Pictures ---- */

static GdkPixbuf *placeholder(void)
{
	GdkPixbuf *p = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 120, 80);
	gdk_pixbuf_fill(p, 0xd8d8dcff);
	return p;
}

/* The picture as the note shows it: its small copy, made again from the picture
 * itself if that has gone. */
static GdkPixbuf *picture_pixbuf(const char *name)
{
	if (!picture_cache)
		picture_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
	GdkPixbuf *p = g_hash_table_lookup(picture_cache, name);
	if (p)
		return g_object_ref(p);
	g_autofree char *view = store_picture_view_path(name);
	p = gdk_pixbuf_new_from_file(view, NULL);
	if (!p) {
		g_autofree char *orig = store_picture_path(name);
		GdkPixbuf *full = gdk_pixbuf_new_from_file_at_scale(orig, VIEW_MAX, VIEW_MAX, TRUE, NULL);
		if (full) {
			p = gdk_pixbuf_apply_embedded_orientation(full);
			g_object_unref(full);
		}
	}
	if (!p)
		return placeholder();
	g_hash_table_insert(picture_cache, g_strdup(name), g_object_ref(p));
	return p;
}

GdkPixbuf *picture_thumbnail(const char *name, int size)
{
	if (!name || strchr(name, '/'))
		return NULL;
	g_autoptr(GdkPixbuf) p = picture_pixbuf(name);
	int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p);
	/* Filled, not fitted: the middle of it, square. */
	double k = (double)size / MIN(w, h);
	int sw = MAX(size, (int)(w * k + .5)), sh = MAX(size, (int)(h * k + .5));
	g_autoptr(GdkPixbuf) scaled = gdk_pixbuf_scale_simple(p, sw, sh, GDK_INTERP_BILINEAR);
	g_autoptr(GdkPixbuf) mid = gdk_pixbuf_new_subpixbuf(scaled, (sw - size) / 2, (sh - size) / 2, size, size);
	return gdk_pixbuf_copy(mid);
}

/* ---- The note as stored: reading ---- */

typedef struct {
	int flags;
	char *text;             /* or */
	char *picture;          /* or */
	GPtrArray *table;       /* rows: GPtrArray of char* (a cell's words) */
} Item;

typedef struct {
	Style s;
	GPtrArray *items;       /* Item* */
} Line;

static void item_free(Item *i)
{
	g_free(i->text);
	g_free(i->picture);
	if (i->table)
		g_ptr_array_free(i->table, TRUE);
	g_free(i);
}

static void line_free(Line *l)
{
	g_ptr_array_free(l->items, TRUE);
	g_free(l);
}

static Line *line_new(void)
{
	Line *l = g_new0(Line, 1);
	l->items = g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
	return l;
}

typedef struct {
	GPtrArray *lines;       /* Line* */
	Line *cur;
	int flags;
	GPtrArray *table, *row; /* a table being read, and its row */
	GString *cell;          /* ...and the cell: NULL outside one */
} Reader;

static Para para_named(const char *s)
{
	for (int p = 0; p < P_COUNT; p++)
		if (s && !strcmp(s, para_names[p]))
			return p;
	return P_BODY;
}

static void rd_start(GMarkupParseContext *c, const char *el, const char **names, const char **values,
		     gpointer data, GError **error)
{
	(void)c; (void)error;
	Reader *r = data;
	if (!strcmp(el, "p")) {
		r->cur = line_new();
		g_ptr_array_add(r->lines, r->cur);
		for (int i = 0; names[i]; i++) {
			if (!strcmp(names[i], "s"))
				r->cur->s.p = para_named(values[i]);
			else if (!strcmp(names[i], "l"))
				r->cur->s.level = CLAMP(atoi(values[i]), 0, 3);
			else if (!strcmp(names[i], "d"))
				r->cur->s.done = values[i][0] == '1';
		}
		if (!P_IS_LIST(r->cur->s.p))
			r->cur->s.level = 0;
		if (r->cur->s.p != P_CHECK)
			r->cur->s.done = FALSE;
	} else if (!strcmp(el, "r")) {
		r->flags = 0;
		for (int i = 0; names[i]; i++)
			if (!strcmp(names[i], "f"))
				for (const char *f = values[i]; *f; f++)
					for (int k = 0; k < 4; k++)
						if (*f == inl_letters[k])
							r->flags |= 1 << k;
	} else if (!strcmp(el, "table") && r->cur) {
		Item *it = g_new0(Item, 1);
		it->table = r->table = g_ptr_array_new_with_free_func((GDestroyNotify)g_ptr_array_unref);
		g_ptr_array_add(r->cur->items, it);
	} else if (!strcmp(el, "tr") && r->table) {
		r->row = g_ptr_array_new_with_free_func(g_free);
		g_ptr_array_add(r->table, r->row);
	} else if (!strcmp(el, "td") && r->row) {
		r->cell = g_string_new(NULL);
	} else if (!strcmp(el, "img") && r->cur) {
		for (int i = 0; names[i]; i++)
			if (!strcmp(names[i], "src") && *values[i] && !strchr(values[i], '/')) {
				Item *it = g_new0(Item, 1);
				it->picture = g_strdup(values[i]);
				g_ptr_array_add(r->cur->items, it);
			}
	}
}

static void rd_end(GMarkupParseContext *c, const char *el, gpointer data, GError **error)
{
	(void)c; (void)error;
	Reader *r = data;
	if (!strcmp(el, "r"))
		r->flags = 0;
	else if (!strcmp(el, "td") && r->cell)
		g_ptr_array_add(r->row, g_string_free(g_steal_pointer(&r->cell), FALSE));
	else if (!strcmp(el, "tr"))
		r->row = NULL;
	else if (!strcmp(el, "table"))
		r->table = NULL;
	else if (!strcmp(el, "p"))
		r->cur = NULL;
}

static void rd_text(GMarkupParseContext *c, const char *text, gsize len, gpointer data, GError **error)
{
	(void)c; (void)error;
	Reader *r = data;
	if (r->cell) {
		g_string_append_len(r->cell, text, (gssize)len);
		return;
	}
	if (!r->cur || !len || r->table)
		return;
	Item *last = r->cur->items->len ? g_ptr_array_index(r->cur->items, r->cur->items->len - 1) : NULL;
	if (last && last->text && last->flags == r->flags) {
		char *joined = g_strdup_printf("%s%.*s", last->text, (int)len, text);
		g_free(last->text);
		last->text = joined;
		return;
	}
	Item *it = g_new0(Item, 1);
	it->flags = r->flags;
	it->text = g_strndup(text, len);
	g_ptr_array_add(r->cur->items, it);
}

/* A stored body as lines. Anything that isn't Notes' XML is taken as plain text, its
 * first line the title. */
static GPtrArray *read_body(const char *body)
{
	GPtrArray *lines = g_ptr_array_new_with_free_func((GDestroyNotify)line_free);
	if (!body || !*body)
		return lines;
	if (!g_str_has_prefix(body, "<note")) {
		g_auto(GStrv) parts = g_strsplit(body, "\n", -1);
		for (char **p = parts; *p; p++) {
			Line *l = line_new();
			l->s.p = p == parts ? P_TITLE : P_BODY;
			if (**p) {
				Item *it = g_new0(Item, 1);
				it->text = g_strdup(*p);
				g_ptr_array_add(l->items, it);
			}
			g_ptr_array_add(lines, l);
		}
		return lines;
	}
	static const GMarkupParser parser = {rd_start, rd_end, rd_text, NULL, NULL};
	Reader r = {lines, NULL, 0, NULL, NULL, NULL};
	GMarkupParseContext *c = g_markup_parse_context_new(&parser, 0, &r, NULL);
	GError *e = NULL;
	if (!g_markup_parse_context_parse(c, body, -1, &e) || !g_markup_parse_context_end_parse(c, &e)) {
		g_printerr("g4-notes: a note couldn't be read in full: %s\n", e ? e->message : "?");
		g_clear_error(&e);
	}
	g_markup_parse_context_free(c);
	if (r.cell)
		g_string_free(r.cell, TRUE);
	return lines;
}

/* ---- Tables ---- */

/* A grid of cells, each a line of words: Tab and Shift-Tab go from cell to cell (Tab in the
 * last one adds a row), Return and the arrow keys go up and down, and a right-click adds and
 * takes away rows and columns. Changing a cell changes the note. */
typedef struct {
	NotesView *v;
	GtkWidget *grid;
	GtkTextChildAnchor *anchor;
	int rows, cols;
} Table;

static void pend(NotesView *v, const GtkTextIter *a, const GtkTextIter *b);

static GtkWidget *cell_at(Table *t, int r, int c) { return gtk_grid_get_child_at(GTK_GRID(t->grid), c, r); }

static void cell_place(Table *t, GtkWidget *cell, int *r, int *c)
{
	gtk_container_child_get(GTK_CONTAINER(t->grid), cell, "top-attach", r, "left-attach", c, NULL);
}

/* (the note's words changed, as a change to its text would say: the window saves) */
static void table_changed(Table *t)
{
	if (t->v->loading)
		return;
	gtk_text_buffer_set_modified(t->v->buf, TRUE);
	g_signal_emit_by_name(t->v->buf, "changed");
}

/* A column as wide as its longest words (10 to 40 characters). */
static void fit_column(Table *t, int c)
{
	int most = 10;
	for (int r = 0; r < t->rows; r++) {
		GtkWidget *cell = cell_at(t, r, c);
		if (cell)
			most = MAX(most, (int)g_utf8_strlen(gtk_entry_get_text(GTK_ENTRY(cell)), -1) + 1);
	}
	most = MIN(most, 40);
	for (int r = 0; r < t->rows; r++) {
		GtkWidget *cell = cell_at(t, r, c);
		if (cell && gtk_entry_get_width_chars(GTK_ENTRY(cell)) != most)
			gtk_entry_set_width_chars(GTK_ENTRY(cell), most);
	}
}

static void on_cell_changed(GtkEditable *e, Table *t)
{
	int r, c;
	cell_place(t, GTK_WIDGET(e), &r, &c);
	fit_column(t, c);
	table_changed(t);
}
static gboolean on_cell_key(GtkWidget *cell, GdkEventKey *e, Table *t);
static void on_cell_popup(GtkEntry *cell, GtkWidget *menu, Table *t);

static GtkWidget *cell_new(Table *t, const char *words)
{
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_has_frame(GTK_ENTRY(e), FALSE);
	gtk_entry_set_width_chars(GTK_ENTRY(e), 12);
	gtk_entry_set_text(GTK_ENTRY(e), words ? words : "");
	gtk_style_context_add_class(gtk_widget_get_style_context(e), "cell");
	g_signal_connect(e, "changed", G_CALLBACK(on_cell_changed), t);
	g_signal_connect(e, "key-press-event", G_CALLBACK(on_cell_key), t);
	g_signal_connect(e, "populate-popup", G_CALLBACK(on_cell_popup), t);
	gtk_widget_show(e);
	return e;
}

static void table_add_row(Table *t, int at)
{
	gtk_grid_insert_row(GTK_GRID(t->grid), at);
	for (int c = 0; c < t->cols; c++)
		gtk_grid_attach(GTK_GRID(t->grid), cell_new(t, ""), c, at, 1, 1);
	t->rows++;
	table_changed(t);
}

static void table_add_col(Table *t, int at)
{
	gtk_grid_insert_column(GTK_GRID(t->grid), at);
	for (int r = 0; r < t->rows; r++)
		gtk_grid_attach(GTK_GRID(t->grid), cell_new(t, ""), at, r, 1, 1);
	t->cols++;
	table_changed(t);
}

static void table_remove(Table *t)
{
	NotesView *v = t->v;
	GtkTextIter a, z;
	gtk_text_buffer_get_iter_at_child_anchor(v->buf, &a, t->anchor);
	z = a;
	gtk_text_iter_forward_char(&z);
	gtk_widget_grab_focus(GTK_WIDGET(v));
	gtk_text_buffer_begin_user_action(v->buf);
	gtk_text_buffer_delete(v->buf, &a, &z);
	gtk_text_buffer_end_user_action(v->buf);
}

static void table_drop_row(Table *t, int r)
{
	if (t->rows <= 1) {
		table_remove(t);
		return;
	}
	gtk_grid_remove_row(GTK_GRID(t->grid), r);
	t->rows--;
	table_changed(t);
}

static void table_drop_col(Table *t, int c)
{
	if (t->cols <= 1) {
		table_remove(t);
		return;
	}
	gtk_grid_remove_column(GTK_GRID(t->grid), c);
	t->cols--;
	table_changed(t);
}

/* Out of the table, into the note's words: after it (or before). */
static void table_leave(Table *t, gboolean after)
{
	GtkTextIter at;
	gtk_text_buffer_get_iter_at_child_anchor(t->v->buf, &at, t->anchor);
	if (after)
		gtk_text_iter_forward_char(&at);
	gtk_text_buffer_place_cursor(t->v->buf, &at);
	gtk_widget_grab_focus(GTK_WIDGET(t->v));
}

static void cell_focus(Table *t, int r, int c)
{
	GtkWidget *cell = cell_at(t, r, c);
	if (cell)
		gtk_widget_grab_focus(cell);
}

static gboolean on_cell_key(GtkWidget *cell, GdkEventKey *e, Table *t)
{
	int r, c;
	cell_place(t, cell, &r, &c);
	if (e->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SUPER_MASK | GDK_MOD4_MASK))
		return FALSE;
	switch (e->keyval) {
	case GDK_KEY_Tab:
		if (c + 1 < t->cols)
			cell_focus(t, r, c + 1);
		else if (r + 1 < t->rows)
			cell_focus(t, r + 1, 0);
		else {
			table_add_row(t, t->rows);
			cell_focus(t, t->rows - 1, 0);
		}
		return TRUE;
	case GDK_KEY_ISO_Left_Tab:
		if (c > 0)
			cell_focus(t, r, c - 1);
		else if (r > 0)
			cell_focus(t, r - 1, t->cols - 1);
		return TRUE;
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter:
		if (r + 1 < t->rows)
			cell_focus(t, r + 1, c);
		else {
			table_add_row(t, t->rows);
			cell_focus(t, t->rows - 1, c);
		}
		return TRUE;
	case GDK_KEY_Down:
		if (r + 1 < t->rows)
			cell_focus(t, r + 1, c);
		else
			table_leave(t, TRUE);
		return TRUE;
	case GDK_KEY_Up:
		if (r > 0)
			cell_focus(t, r - 1, c);
		else
			table_leave(t, FALSE);
		return TRUE;
	case GDK_KEY_Escape:
		table_leave(t, TRUE);
		return TRUE;
	default:
		return FALSE;
	}
}

typedef struct {
	Table *t;
	int r, c, what;
} CellCmd;

static void on_cell_cmd(GtkMenuItem *i, CellCmd *k)
{
	(void)i;
	switch (k->what) {
	case 0: table_add_row(k->t, k->r); break;
	case 1: table_add_row(k->t, k->r + 1); break;
	case 2: table_add_col(k->t, k->c); break;
	case 3: table_add_col(k->t, k->c + 1); break;
	case 4: table_drop_row(k->t, k->r); break;
	case 5: table_drop_col(k->t, k->c); break;
	default: table_remove(k->t); break;
	}
}

/* A cell's right-click menu: the table's own commands above the words' (Cut, Copy, Paste). */
static void on_cell_popup(GtkEntry *cell, GtkWidget *menu, Table *t)
{
	if (!GTK_IS_MENU(menu))
		return;
	int r, c;
	cell_place(t, GTK_WIDGET(cell), &r, &c);
	static const char *const names[] = {"Add Row Above", "Add Row Below", "Add Column Before", "Add Column After",
					    "Delete Row", "Delete Column", "Delete Table"};
	GtkWidget *sep = gtk_separator_menu_item_new();
	gtk_widget_show(sep);
	gtk_menu_shell_prepend(GTK_MENU_SHELL(menu), sep);
	for (int i = G_N_ELEMENTS(names) - 1; i >= 0; i--) {
		GtkWidget *it = gtk_menu_item_new_with_label(names[i]);
		CellCmd *k = g_new(CellCmd, 1);
		*k = (CellCmd){t, r, c, i};
		g_signal_connect_data(it, "activate", G_CALLBACK(on_cell_cmd), k, (GClosureNotify)(void (*)(void))g_free, 0);
		gtk_widget_show(it);
		gtk_menu_shell_prepend(GTK_MENU_SHELL(menu), it);
		if (i == 4 || i == 2) {
			GtkWidget *s2 = gtk_separator_menu_item_new();
			gtk_widget_show(s2);
			gtk_menu_shell_prepend(GTK_MENU_SHELL(menu), s2);
		}
	}
}

/* A table in at the iter (moved past it), with these rows of words. */
static Table *put_table(NotesView *v, GtkTextIter *at, GPtrArray *rows)
{
	Table *t = g_new0(Table, 1);
	t->v = v;
	t->grid = gtk_grid_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(t->grid), "notes-table");
	t->rows = (int)rows->len;
	for (guint r = 0; r < rows->len; r++)
		t->cols = MAX(t->cols, (int)((GPtrArray *)rows->pdata[r])->len);
	t->cols = MAX(t->cols, 1);
	t->rows = MAX(t->rows, 1);
	for (int r = 0; r < t->rows; r++) {
		GPtrArray *row = (guint)r < rows->len ? rows->pdata[r] : NULL;
		for (int c = 0; c < t->cols; c++)
			gtk_grid_attach(GTK_GRID(t->grid), cell_new(t, row && (guint)c < row->len ? row->pdata[c] : ""), c, r, 1, 1);
	}
	for (int c = 0; c < t->cols; c++)
		fit_column(t, c);
	t->anchor = gtk_text_buffer_create_child_anchor(v->buf, at);
	g_object_set_data_full(G_OBJECT(t->anchor), "notes-table", t, g_free);
	gtk_widget_show(t->grid);
	gtk_text_view_add_child_at_anchor(GTK_TEXT_VIEW(v), t->grid, t->anchor);
	return t;
}

/* Format > Table: two columns of two rows on a line of their own at the cursor, the first
 * cell ready for words. */
void editor_insert_table(GtkWidget *view)
{
	NotesView *v = NV(view);
	GPtrArray *rows = g_ptr_array_new_with_free_func((GDestroyNotify)g_ptr_array_unref);
	for (int r = 0; r < 2; r++) {
		GPtrArray *row = g_ptr_array_new_with_free_func(g_free);
		g_ptr_array_add(row, g_strdup(""));
		g_ptr_array_add(row, g_strdup(""));
		g_ptr_array_add(rows, row);
	}
	gtk_text_buffer_begin_user_action(v->buf);
	gtk_text_buffer_delete_selection(v->buf, TRUE, TRUE);
	GtkTextIter c;
	gtk_text_buffer_get_iter_at_mark(v->buf, &c, gtk_text_buffer_get_insert(v->buf));
	if (!gtk_text_iter_starts_line(&c))
		gtk_text_buffer_insert(v->buf, &c, "\n", 1);
	Table *t = put_table(v, &c, rows);
	if (gtk_text_iter_is_end(&c) || !gtk_text_iter_ends_line(&c)) {
		gtk_text_buffer_insert(v->buf, &c, "\n", 1);
		gtk_text_iter_backward_char(&c);
	}
	gtk_text_buffer_place_cursor(v->buf, &c);
	gtk_text_buffer_end_user_action(v->buf);
	g_ptr_array_free(rows, TRUE);
	cell_focus(t, 0, 0);
}

static void on_anchor_before(GtkTextBuffer *b, GtkTextIter *at, GtkTextChildAnchor *a, NotesView *v)
{
	(void)b; (void)a;
	if (!v->loading && !v->pending)
		v->src = line_style(v, gtk_text_iter_get_line(at));
}

static void on_anchor_after(GtkTextBuffer *b, GtkTextIter *at, GtkTextChildAnchor *a, NotesView *v)
{
	(void)a;
	if (v->loading)
		return;
	int off = gtk_text_iter_get_offset(at);
	GtkTextIter s;
	gtk_text_buffer_get_iter_at_offset(b, &s, off - 1);
	pend(v, &s, at);
	gtk_text_buffer_get_iter_at_offset(b, at, off);
}

/* ---- Into the view ---- */

static void clear_snaps(GQueue *q)
{
	Snap *s;
	while ((s = g_queue_pop_head(q))) {
		g_free(s->xml);
		g_free(s);
	}
}

static void fill(NotesView *v, const char *body)
{
	v->loading = TRUE;
	gtk_text_buffer_set_text(v->buf, "", 0);
	g_autoptr(GPtrArray) lines = read_body(body);
	if (!lines->len) {
		/* A new note: its first line is its title. */
		Line *l = line_new();
		l->s.p = P_TITLE;
		g_ptr_array_add(lines, l);
	}
	GtkTextIter end;
	for (guint i = 0; i < lines->len; i++) {
		Line *l = lines->pdata[i];
		gtk_text_buffer_get_end_iter(v->buf, &end);
		if (i > 0)
			gtk_text_buffer_insert(v->buf, &end, "\n", 1);
		for (guint k = 0; k < l->items->len; k++) {
			Item *it = l->items->pdata[k];
			if (it->picture) {
				GdkPixbuf *p = picture_pixbuf(it->picture);
				g_object_set_data_full(G_OBJECT(p), "notes-picture", g_strdup(it->picture), g_free);
				gtk_text_buffer_insert_pixbuf(v->buf, &end, p);
				g_object_unref(p);
				continue;
			}
			if (it->table) {
				put_table(v, &end, it->table);
				continue;
			}
			int at = gtk_text_iter_get_offset(&end);
			gtk_text_buffer_insert(v->buf, &end, it->text, -1);
			if (it->flags) {
				GtkTextIter a;
				gtk_text_buffer_get_iter_at_offset(v->buf, &a, at);
				apply_flags(v, &a, &end, it->flags);
			}
		}
	}
	set_tail(v, (Style){P_BODY, 0, FALSE});
	for (guint i = 0; i < lines->len; i++)
		apply_style(v, (int)i, ((Line *)lines->pdata[i])->s);
	v->loading = FALSE;
	v->pending = FALSE;
	v->typing = 0;
	gtk_widget_queue_draw(GTK_WIDGET(v));
}

void editor_load(GtkWidget *view, const char *body)
{
	NotesView *v = NV(view);
	fill(v, body);
	clear_snaps(&v->undo);
	clear_snaps(&v->redo);
	v->burst = FALSE;
	GtkTextIter end;
	/* The cursor at the end of a note with words; on the title line of a new one. */
	gtk_text_buffer_get_end_iter(v->buf, &end);
	gtk_text_buffer_place_cursor(v->buf, &end);
	gtk_text_buffer_set_modified(v->buf, FALSE);
}

/* ---- Out of the view ---- */

static void escape_into(GString *g, const char *text, gssize len)
{
	/* XML has no room for most control characters: they're left out. */
	g_autofree char *clean = g_strndup(text, len < 0 ? strlen(text) : (gsize)len);
	for (char *c = clean; *c; c++)
		if ((guchar)*c < 0x20 && *c != '\t')
			*c = ' ';
	g_autofree char *esc = g_markup_escape_text(clean, -1);
	g_string_append(g, esc);
}

static void trimmed_line(GString *out, const char *s, gsize max)
{
	g_autofree char *t = g_strstrip(g_strdup(s));
	if (g_utf8_strlen(t, -1) > (glong)max) {
		char *cut = g_utf8_offset_to_pointer(t, max);
		*cut = 0;
	}
	g_string_assign(out, t);
}

char *editor_save(GtkWidget *view, char **plain, char **title, char **snippet, GPtrArray *pictures)
{
	NotesView *v = NV(view);
	GString *x = g_string_new("<note>");
	GString *words = g_string_new("");
	GString *first = g_string_new(""), *second = g_string_new("");
	int lines = last_line(v) + 1;
	for (int line = 0; line < lines; line++) {
		Style s = line_style(v, line);
		g_string_append(x, "\n<p");
		if (s.p != P_BODY)
			g_string_append_printf(x, " s=\"%s\"", para_names[s.p]);
		if (s.level)
			g_string_append_printf(x, " l=\"%d\"", s.level);
		if (s.done)
			g_string_append(x, " d=\"1\"");
		g_string_append_c(x, '>');
		GString *ltext = g_string_new("");
		GtkTextIter it, end;
		gtk_text_buffer_get_iter_at_line(v->buf, &it, line);
		end = it;
		if (!gtk_text_iter_ends_line(&end))
			gtk_text_iter_forward_to_line_end(&end);
		while (gtk_text_iter_compare(&it, &end) < 0) {
			GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&it);
			if (anchor) {
				Table *t = g_object_get_data(G_OBJECT(anchor), "notes-table");
				if (t) {
					g_string_append(x, "<table>");
					for (int r = 0; r < t->rows; r++) {
						g_string_append(x, "<tr>");
						for (int c = 0; c < t->cols; c++) {
							const char *words = gtk_entry_get_text(GTK_ENTRY(cell_at(t, r, c)));
							g_string_append(x, "<td>");
							escape_into(x, words, -1);
							g_string_append(x, "</td>");
							g_string_append(ltext, words);
							g_string_append_c(ltext, c + 1 < t->cols ? '\t' : '\n');
						}
						g_string_append(x, "</tr>");
					}
					g_string_append(x, "</table>");
				}
				gtk_text_iter_forward_char(&it);
				continue;
			}
			GdkPixbuf *pb = gtk_text_iter_get_pixbuf(&it);
			if (pb) {
				const char *name = g_object_get_data(G_OBJECT(pb), "notes-picture");
				if (name) {
					g_string_append_printf(x, "<img src=\"%s\"/>", name);
					if (pictures)
						g_ptr_array_add(pictures, g_strdup(name));
				}
				gtk_text_iter_forward_char(&it);
				continue;
			}
			/* A run that looks the same, up to the next change or picture. */
			int f = flags_at(v, &it);
			GtkTextIter next = it;
			gtk_text_iter_forward_to_tag_toggle(&next, NULL);
			if (gtk_text_iter_compare(&next, &end) > 0)
				next = end;
			g_autofree char *slice = gtk_text_iter_get_slice(&it, &next);
			char *obj = strstr(slice, "\xef\xbf\xbc");      /* U+FFFC: a picture */
			if (obj) {
				/* Up to it: the picture is the next run. */
				*obj = 0;
				next = it;
				gtk_text_iter_forward_chars(&next, g_utf8_strlen(slice, -1));
			}
			if (*slice) {
				if (f) {
					g_string_append(x, "<r f=\"");
					for (int k = 0; k < 4; k++)
						if (f & (1 << k))
							g_string_append_c(x, inl_letters[k]);
					g_string_append(x, "\">");
				}
				escape_into(x, slice, -1);
				if (f)
					g_string_append(x, "</r>");
				g_string_append(ltext, slice);
			}
			if (gtk_text_iter_equal(&next, &it))
				gtk_text_iter_forward_char(&next);
			it = next;
		}
		g_string_append(x, "</p>");
		g_string_append(words, ltext->str);
		g_string_append_c(words, '\n');
		g_strstrip(ltext->str);
		if (*ltext->str) {
			if (!first->len)
				trimmed_line(first, ltext->str, 120);
			else if (!second->len)
				trimmed_line(second, ltext->str, 160);
		}
		g_string_free(ltext, TRUE);
	}
	g_string_append(x, "\n</note>\n");
	if (plain)
		*plain = g_string_free(words, FALSE);
	else
		g_string_free(words, TRUE);
	if (title)
		*title = g_string_free(first, FALSE);
	else
		g_string_free(first, TRUE);
	if (snippet)
		*snippet = g_string_free(second, FALSE);
	else
		g_string_free(second, TRUE);
	return g_string_free(x, FALSE);
}

/* ---- Undo ---- */

static void push_snap(NotesView *v, GQueue *q)
{
	Snap *s = g_new0(Snap, 1);
	s->xml = editor_save(GTK_WIDGET(v), NULL, NULL, NULL, NULL);
	GtkTextIter c;
	gtk_text_buffer_get_iter_at_mark(v->buf, &c, gtk_text_buffer_get_insert(v->buf));
	s->cursor = gtk_text_iter_get_offset(&c);
	Snap *top = g_queue_peek_head(q);
	if (top && !strcmp(top->xml, s->xml)) {
		g_free(s->xml);
		g_free(s);
		return;
	}
	g_queue_push_head(q, s);
	while (g_queue_get_length(q) > UNDO_MAX) {
		Snap *old = g_queue_pop_tail(q);
		g_free(old->xml);
		g_free(old);
	}
}

/* Before a change of style, or the start of a burst of typing. */
static void checkpoint(NotesView *v)
{
	if (v->loading)
		return;
	push_snap(v, &v->undo);
	clear_snaps(&v->redo);
}

static void restore(NotesView *v, Snap *s)
{
	fill(v, s->xml);
	GtkTextIter c;
	gtk_text_buffer_get_iter_at_offset(v->buf, &c, s->cursor);
	gtk_text_buffer_place_cursor(v->buf, &c);
	gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(v), gtk_text_buffer_get_insert(v->buf));
	gtk_text_buffer_set_modified(v->buf, TRUE);
	g_free(s->xml);
	g_free(s);
	v->burst = FALSE;
}

gboolean editor_can_undo(GtkWidget *view) { return !g_queue_is_empty(&NV(view)->undo); }
gboolean editor_can_redo(GtkWidget *view) { return !g_queue_is_empty(&NV(view)->redo); }

void editor_undo(GtkWidget *view)
{
	NotesView *v = NV(view);
	Snap *s = g_queue_pop_head(&v->undo);
	if (!s)
		return;
	push_snap(v, &v->redo);
	restore(v, s);
}

void editor_redo(GtkWidget *view)
{
	NotesView *v = NV(view);
	Snap *s = g_queue_pop_head(&v->redo);
	if (!s)
		return;
	push_snap(v, &v->undo);
	restore(v, s);
}

/* ---- Typing: each change keeps its lines' styles whole ---- */

static void pend(NotesView *v, const GtkTextIter *a, const GtkTextIter *b)
{
	if (!v->pending) {
		v->pending = TRUE;
		gtk_text_buffer_move_mark(v->buf, v->pend_start, a);
		gtk_text_buffer_move_mark(v->buf, v->pend_end, b);
		return;
	}
	GtkTextIter s, e;
	gtk_text_buffer_get_iter_at_mark(v->buf, &s, v->pend_start);
	gtk_text_buffer_get_iter_at_mark(v->buf, &e, v->pend_end);
	if (gtk_text_iter_compare(a, &s) < 0)
		gtk_text_buffer_move_mark(v->buf, v->pend_start, a);
	if (gtk_text_iter_compare(b, &e) > 0)
		gtk_text_buffer_move_mark(v->buf, v->pend_end, b);
}

static void on_insert_before(GtkTextBuffer *b, GtkTextIter *at, char *text, int len, NotesView *v)
{
	(void)b; (void)text; (void)len;
	if (v->loading || v->pending)
		return;
	v->src = line_style(v, gtk_text_iter_get_line(at));
}

static void on_insert_after(GtkTextBuffer *b, GtkTextIter *at, char *text, int len, NotesView *v)
{
	if (v->loading)
		return;
	int end_off = gtk_text_iter_get_offset(at);
	int start_off = end_off - (int)g_utf8_strlen(text, len);
	GtkTextIter s, e;
	gtk_text_buffer_get_iter_at_offset(b, &s, start_off);
	gtk_text_buffer_get_iter_at_offset(b, &e, end_off);
	/* What's typed looks as the cursor says (pasted words take their own look after). */
	apply_flags(v, &s, &e, v->typing);
	pend(v, &s, &e);
	gtk_text_buffer_get_iter_at_offset(b, at, end_off);
}

static void on_pixbuf_before(GtkTextBuffer *b, GtkTextIter *at, GdkPixbuf *p, NotesView *v)
{
	(void)b; (void)p;
	if (!v->loading && !v->pending)
		v->src = line_style(v, gtk_text_iter_get_line(at));
}

static void on_pixbuf_after(GtkTextBuffer *b, GtkTextIter *at, GdkPixbuf *p, NotesView *v)
{
	(void)p;
	if (v->loading)
		return;
	int off = gtk_text_iter_get_offset(at);
	GtkTextIter s;
	gtk_text_buffer_get_iter_at_offset(b, &s, off - 1);
	pend(v, &s, at);
	gtk_text_buffer_get_iter_at_offset(b, at, off);
}

static void on_delete_before(GtkTextBuffer *b, GtkTextIter *s, GtkTextIter *e, NotesView *v)
{
	(void)b; (void)e;
	if (v->loading || v->pending)
		return;
	v->src = line_style(v, gtk_text_iter_get_line(s));
}

static void on_delete_after(GtkTextBuffer *b, GtkTextIter *s, GtkTextIter *e, NotesView *v)
{
	(void)b; (void)e;
	if (v->loading)
		return;
	int off = gtk_text_iter_get_offset(s);
	pend(v, s, s);
	gtk_text_buffer_get_iter_at_offset(b, s, off);
	gtk_text_buffer_get_iter_at_offset(b, e, off);
}

/* Whether a line has any style of its own yet (pasted lines bring theirs). */
static gboolean line_tagged(NotesView *v, int line)
{
	GtkTextIter s, e;
	line_range(v, line, &s, &e);
	if (gtk_text_iter_equal(&s, &e))
		return FALSE;
	for (int p = 0; p < P_COUNT; p++)
		if (gtk_text_iter_has_tag(&s, v->para[p]))
			return TRUE;
	return FALSE;
}

static void settle(NotesView *v)
{
	if (!v->pending || v->loading)
		return;
	v->pending = FALSE;
	GtkTextIter s, e;
	gtk_text_buffer_get_iter_at_mark(v->buf, &s, v->pend_start);
	gtk_text_buffer_get_iter_at_mark(v->buf, &e, v->pend_end);
	int a = gtk_text_iter_get_line(&s), z = gtk_text_iter_get_line(&e);
	/* The first line keeps its style; new lines carry a list on (unticked), or
	 * are plain words. */
	Style next = v->src;
	if (!P_IS_LIST(next.p) && next.p != P_MONO)
		next = (Style){P_BODY, 0, FALSE};
	next.done = FALSE;
	for (int line = a; line <= z; line++) {
		if (line == a)
			apply_style(v, line, v->src);
		else if (line_tagged(v, line))
			apply_style(v, line, line_style(v, line));
		else
			apply_style(v, line, next);
	}
}

static void on_begin_action(GtkTextBuffer *b, NotesView *v)
{
	(void)b;
	if (v->loading)
		return;
	gint64 t = g_get_monotonic_time();
	/* One undo takes back a burst of typing: a pause, a click or a style ends it. */
	if (!v->burst || t - v->last_edit > 1200000)
		checkpoint(v);
	v->burst = TRUE;
	v->last_edit = t;
}

static void on_end_action(GtkTextBuffer *b, NotesView *v)
{
	(void)b;
	settle(v);
}

static void on_mark_set(GtkTextBuffer *b, GtkTextIter *at, GtkTextMark *m, NotesView *v)
{
	if (v->loading || m != gtk_text_buffer_get_insert(b))
		return;
	/* A click or an arrow key: what's typed next looks like the words before. */
	v->burst = FALSE;
	GtkTextIter prev = *at;
	if (!gtk_text_iter_starts_line(at) && gtk_text_iter_backward_char(&prev))
		v->typing = flags_at(v, &prev);
	else
		v->typing = gtk_text_iter_ends_line(at) ? 0 : flags_at(v, at);
}

/* ---- Commands ---- */

void editor_set_para(GtkWidget *view, Para p)
{
	NotesView *v = NV(view);
	int a, z;
	selected_lines(v, &a, &z);
	/* Asked for again, a list goes back to plain words. */
	gboolean all = TRUE;
	for (int line = a; line <= z && all; line++)
		all = line_style(v, line).p == p;
	checkpoint(v);
	v->loading = TRUE;
	for (int line = a; line <= z; line++) {
		Style s = line_style(v, line);
		Style n = {all && P_IS_LIST(p) ? P_BODY : p, 0, FALSE};
		if (P_IS_LIST(n.p) && P_IS_LIST(s.p))
			n.level = s.level;
		if (n.p == P_CHECK && s.p == P_CHECK)
			n.done = s.done;
		apply_style(v, line, n);
	}
	v->loading = FALSE;
	v->burst = FALSE;
	gtk_text_buffer_set_modified(v->buf, TRUE);
	g_signal_emit_by_name(v->buf, "changed");
}

Para editor_get_para(GtkWidget *view)
{
	NotesView *v = NV(view);
	GtkTextIter c;
	gtk_text_buffer_get_iter_at_mark(v->buf, &c, gtk_text_buffer_get_insert(v->buf));
	return line_style(v, gtk_text_iter_get_line(&c)).p;
}

void editor_toggle_checklist(GtkWidget *view) { editor_set_para(view, P_CHECK); }

static void toggle_done(NotesView *v, int line)
{
	Style s = line_style(v, line);
	if (s.p != P_CHECK)
		return;
	checkpoint(v);
	v->loading = TRUE;
	s.done = !s.done;
	apply_style(v, line, s);
	v->loading = FALSE;
	v->burst = FALSE;
	gtk_text_buffer_set_modified(v->buf, TRUE);
	g_signal_emit_by_name(v->buf, "changed");
}

void editor_toggle_checked(GtkWidget *view)
{
	NotesView *v = NV(view);
	int a, z;
	selected_lines(v, &a, &z);
	for (int line = a; line <= z; line++)
		toggle_done(v, line);
}

void editor_toggle_inline(GtkWidget *view, int flag)
{
	NotesView *v = NV(view);
	int bit = 0;
	while (bit < 4 && !(flag & (1 << bit)))
		bit++;
	if (bit == 4)
		return;
	GtkTextIter a, b;
	if (!gtk_text_buffer_get_selection_bounds(v->buf, &a, &b)) {
		/* Nothing chosen: it's for what's typed next. */
		v->typing ^= flag;
		return;
	}
	/* All of it already so: take it off; otherwise put it on all. */
	gboolean all = TRUE;
	for (GtkTextIter it = a; gtk_text_iter_compare(&it, &b) < 0 && all; gtk_text_iter_forward_char(&it))
		if (gtk_text_iter_get_char(&it) != '\n' && !gtk_text_iter_has_tag(&it, v->inl[bit]))
			all = FALSE;
	checkpoint(v);
	if (all)
		gtk_text_buffer_remove_tag(v->buf, v->inl[bit], &a, &b);
	else
		gtk_text_buffer_apply_tag(v->buf, v->inl[bit], &a, &b);
	v->typing = all ? v->typing & ~flag : v->typing | flag;
	v->burst = FALSE;
	gtk_text_buffer_set_modified(v->buf, TRUE);
	g_signal_emit_by_name(v->buf, "changed");
}

void editor_indent(GtkWidget *view, int by)
{
	NotesView *v = NV(view);
	int a, z;
	selected_lines(v, &a, &z);
	gboolean any = FALSE;
	for (int line = a; line <= z; line++)
		any |= P_IS_LIST(line_style(v, line).p);
	if (!any)
		return;
	checkpoint(v);
	v->loading = TRUE;
	for (int line = a; line <= z; line++) {
		Style s = line_style(v, line);
		if (!P_IS_LIST(s.p))
			continue;
		s.level = CLAMP(s.level + by, 0, 3);
		apply_style(v, line, s);
	}
	v->loading = FALSE;
	v->burst = FALSE;
	gtk_text_buffer_set_modified(v->buf, TRUE);
	g_signal_emit_by_name(v->buf, "changed");
}

/* ---- Pictures in ---- */

static char *new_picture_name(const char *ext)
{
	g_autofree char *id = g_uuid_string_random();
	char *dash;
	while ((dash = strchr(id, '-')))
		memmove(dash, dash + 1, strlen(dash));
	id[16] = 0;
	return g_strconcat(id, ".", ext, NULL);
}

/* Put a picture (already in the pictures folder, as name) in at the cursor, on a line
 * of its own, and its small copy beside it. */
static void put_picture(NotesView *v, const char *name, GdkPixbuf *full)
{
	int w = gdk_pixbuf_get_width(full), h = gdk_pixbuf_get_height(full);
	double k = MIN(1.0, (double)VIEW_MAX / MAX(w, h));
	g_autoptr(GdkPixbuf) view = gdk_pixbuf_scale_simple(full, MAX(1, (int)(w * k)), MAX(1, (int)(h * k)),
							    GDK_INTERP_BILINEAR);
	g_autofree char *view_path = store_picture_view_path(name);
	if (gdk_pixbuf_get_has_alpha(view))
		gdk_pixbuf_save(view, view_path, "png", NULL, NULL);
	else
		gdk_pixbuf_save(view, view_path, "jpeg", NULL, "quality", "88", NULL);
	if (!picture_cache)
		picture_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
	g_hash_table_insert(picture_cache, g_strdup(name), g_object_ref(view));

	GdkPixbuf *shown = g_object_ref(view);
	g_object_set_data_full(G_OBJECT(shown), "notes-picture", g_strdup(name), g_free);
	gtk_text_buffer_begin_user_action(v->buf);
	gtk_text_buffer_delete_selection(v->buf, TRUE, TRUE);
	GtkTextIter c;
	gtk_text_buffer_get_iter_at_mark(v->buf, &c, gtk_text_buffer_get_insert(v->buf));
	if (!gtk_text_iter_starts_line(&c)) {
		gtk_text_buffer_insert(v->buf, &c, "\n", 1);
	}
	gtk_text_buffer_insert_pixbuf(v->buf, &c, shown);
	if (!gtk_text_iter_ends_line(&c)) {
		gtk_text_buffer_insert(v->buf, &c, "\n", 1);
		gtk_text_iter_backward_char(&c);
	}
	gtk_text_buffer_place_cursor(v->buf, &c);
	gtk_text_buffer_end_user_action(v->buf);
	g_object_unref(shown);
	gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(v), gtk_text_buffer_get_insert(v->buf));
}

gboolean editor_insert_picture(GtkWidget *view, const char *file, GError **error)
{
	GdkPixbuf *raw = gdk_pixbuf_new_from_file(file, error);
	if (!raw)
		return FALSE;
	GdkPixbuf *full = gdk_pixbuf_apply_embedded_orientation(raw);
	g_object_unref(raw);
	/* The picture is kept as it was given, beside the note's own copy. */
	const char *dot = strrchr(file, '.');
	g_autofree char *ext = dot && strlen(dot) <= 5 && !strchr(dot, '/') ? g_ascii_strdown(dot + 1, -1) : g_strdup("png");
	g_autofree char *name = new_picture_name(*ext ? ext : "png");
	g_autofree char *dest = store_picture_path(name);
	g_autoptr(GFile) from = g_file_new_for_path(file);
	g_autoptr(GFile) to = g_file_new_for_path(dest);
	if (!g_file_copy(from, to, G_FILE_COPY_NONE, NULL, NULL, NULL, error)) {
		g_object_unref(full);
		return FALSE;
	}
	put_picture(NV(view), name, full);
	g_object_unref(full);
	return TRUE;
}

void editor_insert_pixbuf(GtkWidget *view, GdkPixbuf *pixbuf)
{
	g_autofree char *name = new_picture_name("png");
	g_autofree char *dest = store_picture_path(name);
	if (!gdk_pixbuf_save(pixbuf, dest, "png", NULL, NULL))
		return;
	put_picture(NV(view), name, pixbuf);
}

static void on_drop(GtkWidget *w, GdkDragContext *ctx, int x, int y, GtkSelectionData *data, guint info, guint time,
		    gpointer u)
{
	(void)info; (void)u;
	g_auto(GStrv) uris = gtk_selection_data_get_uris(data);
	if (!uris || !uris[0])
		return;
	gboolean any = FALSE;
	int bx, by;
	gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(w), GTK_TEXT_WINDOW_WIDGET, x, y, &bx, &by);
	GtkTextIter at;
	gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(w), &at, bx, by);
	gtk_text_buffer_place_cursor(NV(w)->buf, &at);
	for (char **u2 = uris; *u2; u2++) {
		g_autofree char *path = g_filename_from_uri(*u2, NULL, NULL);
		if (!path)
			continue;
		g_autofree char *type = g_content_type_guess(path, NULL, 0, NULL);
		if (!type || !g_content_type_is_a(type, "image/*"))
			continue;
		if (editor_insert_picture(w, path, NULL))
			any = TRUE;
	}
	if (any) {
		g_signal_stop_emission_by_name(w, "drag-data-received");
		gtk_drag_finish(ctx, TRUE, FALSE, time);
	}
}

/* ---- Drawing the bullets, numbers and checkboxes ---- */

static int number_of(NotesView *v, int line, int level)
{
	int n = 1;
	for (int l = line - 1; l >= 0; l--) {
		Style s = line_style(v, l);
		if (!P_IS_LIST(s.p) || s.level < level)
			break;
		if (s.level > level)
			continue;
		if (s.p != P_NUMBER)
			break;
		n++;
	}
	return n;
}

static void notes_view_draw_layer(GtkTextView *tv, GtkTextViewLayer layer, cairo_t *cr)
{
	if (GTK_TEXT_VIEW_CLASS(notes_view_parent_class)->draw_layer)
		GTK_TEXT_VIEW_CLASS(notes_view_parent_class)->draw_layer(tv, layer, cr);
	if (layer != GTK_TEXT_VIEW_LAYER_ABOVE_TEXT)
		return;
	NotesView *v = NV(tv);
	GtkWidget *w = GTK_WIDGET(tv);
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	GdkRGBA fg, accent, ring;
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
	if (!gtk_style_context_lookup_color(sc, "theme_selected_bg_color", &accent))
		gdk_rgba_parse(&accent, "#0a78f0");
	ring = fg;
	ring.alpha *= .45;

	GdkRectangle vis;
	gtk_text_view_get_visible_rect(tv, &vis);
	GtkTextIter it;
	gtk_text_view_get_line_at_y(tv, &it, vis.y, NULL);
	int line = gtk_text_iter_get_line(&it), last = last_line(v);
	for (; line <= last; line++) {
		gtk_text_buffer_get_iter_at_line(v->buf, &it, line);
		GdkRectangle r;
		gtk_text_view_get_iter_location(tv, &it, &r);
		if (r.y > vis.y + vis.height)
			break;
		Style s = line_style(v, line);
		if (!P_IS_LIST(s.p))
			continue;
		/* The first row of the line: as tall as its text (a picture makes it taller). */
		int lh = r.height;
		PangoLayout *pl = gtk_widget_create_pango_layout(w, "8");
		int tw, th;
		pango_layout_get_pixel_size(pl, &tw, &th);
		if (gtk_text_iter_get_pixbuf(&it))
			lh = th;
		double box = MARGIN + INDENT * s.level;
		double cy = r.y + lh / 2.0;
		cairo_save(cr);
		cairo_new_path(cr);
		if (s.p == P_CHECK) {
			double cx = box + INDENT - 12.5, rad = 7.5;
			if (s.done) {
				gdk_cairo_set_source_rgba(cr, &accent);
				cairo_arc(cr, cx, cy, rad, 0, 2 * G_PI);
				cairo_fill(cr);
				cairo_set_source_rgb(cr, 1, 1, 1);
				cairo_set_line_width(cr, 1.8);
				cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
				cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
				cairo_move_to(cr, cx - 3.6, cy + .2);
				cairo_line_to(cr, cx - 1, cy + 2.8);
				cairo_line_to(cr, cx + 3.8, cy - 2.6);
				cairo_stroke(cr);
			} else {
				gdk_cairo_set_source_rgba(cr, &ring);
				cairo_set_line_width(cr, 1.2);
				cairo_arc(cr, cx, cy, rad - .6, 0, 2 * G_PI);
				cairo_stroke(cr);
			}
		} else {
			char mark[16];
			if (s.p == P_NUMBER)
				g_snprintf(mark, sizeof mark, "%d.", number_of(v, line, s.level));
			else
				g_strlcpy(mark, s.p == P_DASH ? "\xe2\x80\x93" : s.level % 2 ? "\xe2\x97\xa6" : "\xe2\x80\xa2",
					  sizeof mark);
			pango_layout_set_text(pl, mark, -1);
			pango_layout_get_pixel_size(pl, &tw, &th);
			gdk_cairo_set_source_rgba(cr, &fg);
			cairo_move_to(cr, box + INDENT - 7 - tw, cy - th / 2.0);
			pango_cairo_show_layout(cr, pl);
		}
		cairo_restore(cr);
		g_object_unref(pl);
	}
}

/* ---- Keys and clicks ---- */

static gboolean on_checkbox(NotesView *v, double ex, double ey, int *line_out)
{
	GtkTextView *tv = GTK_TEXT_VIEW(v);
	int bx, by;
	gtk_text_view_window_to_buffer_coords(tv, GTK_TEXT_WINDOW_TEXT, (int)ex, (int)ey, &bx, &by);
	GtkTextIter it;
	int top;
	gtk_text_view_get_line_at_y(tv, &it, by, &top);
	int line = gtk_text_iter_get_line(&it);
	Style s = line_style(v, line);
	if (s.p != P_CHECK)
		return FALSE;
	GdkRectangle r;
	gtk_text_buffer_get_iter_at_line(v->buf, &it, line);
	gtk_text_view_get_iter_location(tv, &it, &r);
	double box = MARGIN + INDENT * s.level;
	if (bx < box || bx > box + INDENT - 2 || by < r.y || by > r.y + MAX(r.height, 18))
		return FALSE;
	*line_out = line;
	return TRUE;
}

static gboolean notes_view_button_press(GtkWidget *w, GdkEventButton *e)
{
	NotesView *v = NV(w);
	int line;
	if (e->type == GDK_BUTTON_PRESS && e->button == 1 &&
	    e->window == gtk_text_view_get_window(GTK_TEXT_VIEW(w), GTK_TEXT_WINDOW_TEXT) &&
	    on_checkbox(v, e->x, e->y, &line)) {
		toggle_done(v, line);
		return TRUE;
	}
	return GTK_WIDGET_CLASS(notes_view_parent_class)->button_press_event(w, e);
}

static gboolean notes_view_motion(GtkWidget *w, GdkEventMotion *e)
{
	NotesView *v = NV(w);
	int line;
	GdkWindow *tw = gtk_text_view_get_window(GTK_TEXT_VIEW(w), GTK_TEXT_WINDOW_TEXT);
	gboolean over = e->window == tw && on_checkbox(v, e->x, e->y, &line);
	gboolean r = GTK_WIDGET_CLASS(notes_view_parent_class)->motion_notify_event(w, e);
	/* An arrow over a checkbox, not the I-beam: it's clicked, not typed in. */
	static GdkCursor *arrow, *ibeam;
	if (!arrow) {
		arrow = gdk_cursor_new_from_name(gtk_widget_get_display(w), "default");
		ibeam = gdk_cursor_new_from_name(gtk_widget_get_display(w), "text");
	}
	if (over)
		gdk_window_set_cursor(tw, arrow);
	else if (gdk_window_get_cursor(tw) == arrow)
		gdk_window_set_cursor(tw, ibeam);
	return r;
}

static gboolean notes_view_key_press(GtkWidget *w, GdkEventKey *e)
{
	NotesView *v = NV(w);
	GdkModifierType mods = e->state & gtk_accelerator_get_default_mod_mask();
	GtkTextIter c;
	gtk_text_buffer_get_iter_at_mark(v->buf, &c, gtk_text_buffer_get_insert(v->buf));
	int line = gtk_text_iter_get_line(&c);
	Style s = line_style(v, line);
	gboolean sel = gtk_text_buffer_get_selection_bounds(v->buf, NULL, NULL);

	if ((e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter) && !(mods & ~GDK_SHIFT_MASK) && !sel) {
		v->burst = FALSE;
		if (P_IS_LIST(s.p) && line_is_empty(v, line)) {
			/* Return on an empty item ends the list. */
			checkpoint(v);
			v->loading = TRUE;
			apply_style(v, line, (Style){P_BODY, 0, FALSE});
			v->loading = FALSE;
			gtk_text_buffer_set_modified(v->buf, TRUE);
			g_signal_emit_by_name(v->buf, "changed");
			return TRUE;
		}
		gboolean at_end = gtk_text_iter_ends_line(&c);
		Style next = s;
		next.done = FALSE;
		if (!P_IS_LIST(s.p) && s.p != P_MONO && (at_end || s.p == P_BODY))
			next = (Style){P_BODY, 0, FALSE};
		gtk_text_buffer_begin_user_action(v->buf);
		gtk_text_buffer_insert_interactive_at_cursor(v->buf, "\n", 1, TRUE);
		settle(v);
		v->loading = TRUE;
		apply_style(v, line, s);
		apply_style(v, line + 1, next);
		v->loading = FALSE;
		gtk_text_buffer_end_user_action(v->buf);
		gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(w), gtk_text_buffer_get_insert(v->buf));
		return TRUE;
	}
	if (e->keyval == GDK_KEY_BackSpace && !mods && !sel && P_IS_LIST(s.p) && gtk_text_iter_starts_line(&c)) {
		/* At the start of an item: first out a step, then out of the list. */
		checkpoint(v);
		v->loading = TRUE;
		if (s.level > 0)
			s.level--;
		else
			s = (Style){P_BODY, 0, FALSE};
		apply_style(v, line, s);
		v->loading = FALSE;
		gtk_text_buffer_set_modified(v->buf, TRUE);
		g_signal_emit_by_name(v->buf, "changed");
		return TRUE;
	}
	if ((e->keyval == GDK_KEY_Tab || e->keyval == GDK_KEY_ISO_Left_Tab) && P_IS_LIST(s.p) &&
	    !(mods & ~GDK_SHIFT_MASK)) {
		editor_indent(w, (mods & GDK_SHIFT_MASK) || e->keyval == GDK_KEY_ISO_Left_Tab ? -1 : 1);
		return TRUE;
	}
	return GTK_WIDGET_CLASS(notes_view_parent_class)->key_press_event(w, e);
}

/* ---- The view ---- */

static void notes_view_finalize(GObject *o)
{
	NotesView *v = NV(o);
	clear_snaps(&v->undo);
	clear_snaps(&v->redo);
	G_OBJECT_CLASS(notes_view_parent_class)->finalize(o);
}

static void notes_view_class_init(NotesViewClass *k)
{
	GTK_TEXT_VIEW_CLASS(k)->draw_layer = notes_view_draw_layer;
	GTK_WIDGET_CLASS(k)->button_press_event = notes_view_button_press;
	GTK_WIDGET_CLASS(k)->key_press_event = notes_view_key_press;
	GTK_WIDGET_CLASS(k)->motion_notify_event = notes_view_motion;
	G_OBJECT_CLASS(k)->finalize = notes_view_finalize;
}

static void notes_view_init(NotesView *v)
{
	GtkTextTagTable *tt = gtk_text_tag_table_new();
	v->buf = gtk_text_buffer_new(tt);
	g_object_unref(tt);
	gtk_text_view_set_buffer(GTK_TEXT_VIEW(v), v->buf);
	g_object_unref(v->buf);

	/* The paragraph styles first, then how far in a list is, then the words' own
	 * looks: later tags win where they disagree. */
	GtkTextBuffer *b = v->buf;
	v->para[P_BODY] = gtk_text_buffer_create_tag(b, "p-body", "left-margin", MARGIN, NULL);
	v->para[P_TITLE] = gtk_text_buffer_create_tag(b, "p-title", "left-margin", MARGIN, "scale", 1.6,
						      "weight", PANGO_WEIGHT_BOLD, "pixels-below-lines", 6, NULL);
	v->para[P_HEADING] = gtk_text_buffer_create_tag(b, "p-heading", "left-margin", MARGIN, "scale", 1.3,
							"weight", PANGO_WEIGHT_BOLD, "pixels-above-lines", 8,
							"pixels-below-lines", 2, NULL);
	v->para[P_SUBHEADING] = gtk_text_buffer_create_tag(b, "p-subheading", "left-margin", MARGIN, "scale", 1.1,
							   "weight", PANGO_WEIGHT_BOLD, "pixels-above-lines", 4, NULL);
	v->para[P_MONO] = gtk_text_buffer_create_tag(b, "p-mono", "left-margin", MARGIN, "family", "Monospace",
						     "scale", 0.94, NULL);
	for (int p = P_BULLET; p < P_COUNT; p++) {
		char name[24];
		g_snprintf(name, sizeof name, "p-%s", para_names[p]);
		v->para[p] = gtk_text_buffer_create_tag(b, name, "left-margin", MARGIN + INDENT, "pixels-above-lines", 1,
							"pixels-below-lines", 1, NULL);
	}
	for (int l = 1; l < 4; l++) {
		char name[16];
		g_snprintf(name, sizeof name, "level%d", l);
		v->level[l] = gtk_text_buffer_create_tag(b, name, "left-margin", MARGIN + INDENT * (l + 1), NULL);
	}
	v->done = gtk_text_buffer_create_tag(b, "done", NULL);
	v->inl[0] = gtk_text_buffer_create_tag(b, "b", "weight", PANGO_WEIGHT_BOLD, NULL);
	v->inl[1] = gtk_text_buffer_create_tag(b, "i", "style", PANGO_STYLE_ITALIC, NULL);
	v->inl[2] = gtk_text_buffer_create_tag(b, "u", "underline", PANGO_UNDERLINE_SINGLE, NULL);
	v->inl[3] = gtk_text_buffer_create_tag(b, "s", "strikethrough", TRUE, NULL);

	GtkTextIter s;
	gtk_text_buffer_get_start_iter(b, &s);
	v->pend_start = gtk_text_buffer_create_mark(b, NULL, &s, TRUE);
	v->pend_end = gtk_text_buffer_create_mark(b, NULL, &s, FALSE);
	g_queue_init(&v->undo);
	g_queue_init(&v->redo);

	g_signal_connect(b, "insert-text", G_CALLBACK(on_insert_before), v);
	g_signal_connect_after(b, "insert-text", G_CALLBACK(on_insert_after), v);
	g_signal_connect(b, "insert-pixbuf", G_CALLBACK(on_pixbuf_before), v);
	g_signal_connect_after(b, "insert-pixbuf", G_CALLBACK(on_pixbuf_after), v);
	g_signal_connect(b, "insert-child-anchor", G_CALLBACK(on_anchor_before), v);
	g_signal_connect_after(b, "insert-child-anchor", G_CALLBACK(on_anchor_after), v);
	g_signal_connect(b, "delete-range", G_CALLBACK(on_delete_before), v);
	g_signal_connect_after(b, "delete-range", G_CALLBACK(on_delete_after), v);
	g_signal_connect(b, "begin-user-action", G_CALLBACK(on_begin_action), v);
	g_signal_connect(b, "end-user-action", G_CALLBACK(on_end_action), v);
	g_signal_connect(b, "mark-set", G_CALLBACK(on_mark_set), v);

	GtkTextView *tv = GTK_TEXT_VIEW(v);
	gtk_text_view_set_wrap_mode(tv, GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(tv, MARGIN);
	gtk_text_view_set_right_margin(tv, MARGIN);
	gtk_text_view_set_pixels_below_lines(tv, 2);
	/* (Margins, not border windows: those are painted the window's grey.) */
	gtk_text_view_set_top_margin(tv, 4);
	gtk_text_view_set_bottom_margin(tv, 24);
	gtk_widget_add_events(GTK_WIDGET(v), GDK_POINTER_MOTION_MASK);
	gtk_drag_dest_add_uri_targets(GTK_WIDGET(v));
	g_signal_connect(v, "drag-data-received", G_CALLBACK(on_drop), NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(v)), "notes-editor");
	v->tail = (Style){P_BODY, 0, FALSE};
}

GtkWidget *editor_new(void)
{
	return g_object_new(notes_view_get_type(), NULL);
}

/* ---- Out of Notes: plain text, and a web page ---- */

/* how: 0 plain text, 1 a web page's (pictures in it), 2 Pango's markup for printing (the same inline tags,
 * pictures left out) */
static void line_words(GString *g, Line *l, int how)
{
	gboolean html = how != 0;
	for (guint k = 0; k < l->items->len; k++) {
		Item *it = l->items->pdata[k];
		if (it->table) {
			if (html)
				g_string_append(g, "<table>");
			for (guint r = 0; r < it->table->len; r++) {
				GPtrArray *row = it->table->pdata[r];
				if (html)
					g_string_append(g, "<tr>");
				for (guint c = 0; c < row->len; c++) {
					if (html) {
						g_autofree char *esc = g_markup_escape_text(row->pdata[c], -1);
						g_string_append_printf(g, "<td>%s</td>", esc);
					} else {
						g_string_append(g, row->pdata[c]);
						g_string_append_c(g, c + 1 < row->len ? '\t' : '\n');
					}
				}
				if (html)
					g_string_append(g, "</tr>");
			}
			if (html)
				g_string_append(g, "</table>");
			continue;
		}
		if (it->picture) {
			if (how != 1)
				continue;
			g_autofree char *path = store_picture_path(it->picture);
			gchar *data = NULL;
			gsize len = 0;
			GStatBuf sb;
			/* The picture itself in the page, unless it's very big: then the copy
			 * the note shows. */
			if (g_stat(path, &sb) != 0 || sb.st_size > 4 * 1024 * 1024) {
				g_free(path);
				path = store_picture_view_path(it->picture);
			}
			if (g_file_get_contents(path, &data, &len, NULL)) {
				g_autofree char *type = g_content_type_guess(path, (guchar *)data, len, NULL);
				g_autofree char *mime = g_content_type_get_mime_type(type);
				g_autofree char *b64 = g_base64_encode((guchar *)data, len);
				g_string_append_printf(g, "<img src=\"data:%s;base64,%s\" alt=\"\">", mime ? mime : "image/png", b64);
				g_free(data);
			}
			continue;
		}
		if (!html) {
			g_string_append(g, it->text);
			continue;
		}
		static const char *open[4] = {"<b>", "<i>", "<u>", "<s>"}, *close[4] = {"</b>", "</i>", "</u>", "</s>"};
		for (int i = 0; i < 4; i++)
			if (it->flags & (1 << i))
				g_string_append(g, open[i]);
		g_autofree char *esc = g_markup_escape_text(it->text, -1);
		g_string_append(g, esc);
		for (int i = 3; i >= 0; i--)
			if (it->flags & (1 << i))
				g_string_append(g, close[i]);
	}
}

char *export_text(const char *body)
{
	g_autoptr(GPtrArray) lines = read_body(body);
	GString *g = g_string_new("");
	for (guint i = 0; i < lines->len; i++) {
		Line *l = lines->pdata[i];
		for (int k = 0; P_IS_LIST(l->s.p) && k < l->s.level; k++)
			g_string_append(g, "    ");
		switch (l->s.p) {
		case P_BULLET: g_string_append(g, "\xe2\x80\xa2 "); break;
		case P_DASH: g_string_append(g, "- "); break;
		case P_CHECK: g_string_append(g, l->s.done ? "[x] " : "[ ] "); break;
		case P_NUMBER: {
			int n = 1;
			for (int j = (int)i - 1; j >= 0; j--) {
				Line *o = lines->pdata[j];
				if (!P_IS_LIST(o->s.p) || o->s.level < l->s.level)
					break;
				if (o->s.level > l->s.level)
					continue;
				if (o->s.p != P_NUMBER)
					break;
				n++;
			}
			g_string_append_printf(g, "%d. ", n);
			break;
		}
		default: break;
		}
		line_words(g, l, 0);
		g_string_append_c(g, '\n');
	}
	return g_string_free(g, FALSE);
}

/* The note as Pango's markup, for printing: the title, headings and monostyled lines as the note shows
 * them, lists with their bullets, dashes, numbers and checkboxes, bold, italic, underline and strikethrough.
 * (Pictures aren't printed.) */
char *export_markup(const char *body)
{
	g_autoptr(GPtrArray) lines = read_body(body);
	GString *g = g_string_new("");
	for (guint i = 0; i < lines->len; i++) {
		Line *l = lines->pdata[i];
		static const char *open[] = {[P_TITLE] = "<span size=\"x-large\" weight=\"bold\">",
					     [P_HEADING] = "<span size=\"large\" weight=\"bold\">",
					     [P_SUBHEADING] = "<span weight=\"bold\">", [P_MONO] = "<tt>"};
		const char *o = l->s.p < (int)G_N_ELEMENTS(open) ? open[l->s.p] : NULL;
		if (o)
			g_string_append(g, o);
		for (int k = 0; P_IS_LIST(l->s.p) && k < l->s.level; k++)
			g_string_append(g, "\xe2\x80\x83\xe2\x80\x83");     /* two em spaces a level */
		switch (l->s.p) {
		case P_BULLET: g_string_append(g, "\xe2\x80\xa2 "); break;
		case P_DASH: g_string_append(g, "\xe2\x80\x93 "); break;
		case P_CHECK: g_string_append(g, l->s.done ? "\xe2\x98\x91 " : "\xe2\x98\x90 "); break;
		case P_NUMBER: {
			int n = 1;
			for (int j = (int)i - 1; j >= 0; j--) {
				Line *b = lines->pdata[j];
				if (!P_IS_LIST(b->s.p) || b->s.level < l->s.level)
					break;
				if (b->s.level > l->s.level)
					continue;
				if (b->s.p != P_NUMBER)
					break;
				n++;
			}
			g_string_append_printf(g, "%d. ", n);
			break;
		}
		default: break;
		}
		line_words(g, l, 2);
		if (o)
			g_string_append(g, l->s.p == P_MONO ? "</tt>" : "</span>");
		g_string_append_c(g, '\n');
	}
	return g_string_free(g, FALSE);
}

char *export_html(const char *body, const char *title)
{
	g_autoptr(GPtrArray) lines = read_body(body);
	GString *g = g_string_new("<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n");
	g_autofree char *t = g_markup_escape_text(title && *title ? title : "Note", -1);
	g_string_append_printf(g, "<title>%s</title>\n", t);
	g_string_append(g, "<style>\n"
		"body { font-family: -apple-system, \"Helvetica Neue\", Inter, sans-serif; max-width: 42em; margin: 2em auto;"
		" padding: 0 1em; line-height: 1.45; color: #1d1d1f; }\n"
		"ul.checklist { list-style: none; padding-left: 1.4em; }\n"
		"ul.checklist li input { margin: 0 .5em 0 -1.4em; }\n"
		"ul.dashed { list-style: none; } ul.dashed li::before { content: \"\\2013\\00a0\"; margin-left: -1em; }\n"
		"pre { font-family: Menlo, \"JetBrains Mono\", monospace; }\n"
		"img { max-width: 100%; }\n"
		"p { margin: 0 0 .3em; }\n"
		"</style>\n</head>\n<body>\n");
	/* The lists open now, outermost first: each a type and how far in. */
	Para open_type[4];
	int open_n = 0;
	gboolean in_pre = FALSE;
	for (guint i = 0; i <= lines->len; i++) {
		Line *l = i < lines->len ? lines->pdata[i] : NULL;
		gboolean list = l && P_IS_LIST(l->s.p);
		int want = list ? l->s.level + 1 : 0;
		/* Close what's deeper, or of another kind at this depth. */
		while (open_n > want || (open_n == want && open_n > 0 && open_type[open_n - 1] != l->s.p)) {
			open_n--;
			g_string_append(g, open_type[open_n] == P_NUMBER ? "</ol>\n" : "</ul>\n");
		}
		if (in_pre && (!l || l->s.p != P_MONO)) {
			g_string_append(g, "</pre>\n");
			in_pre = FALSE;
		}
		if (!l)
			break;
		while (list && open_n < want) {
			open_type[open_n] = l->s.p;
			g_string_append(g, l->s.p == P_NUMBER ? "<ol>\n" : l->s.p == P_CHECK ? "<ul class=\"checklist\">\n"
					   : l->s.p == P_DASH ? "<ul class=\"dashed\">\n" : "<ul>\n");
			open_n++;
		}
		if (list) {
			g_string_append(g, "<li>");
			if (l->s.p == P_CHECK)
				g_string_append(g, l->s.done ? "<input type=\"checkbox\" checked disabled>"
							     : "<input type=\"checkbox\" disabled>");
			line_words(g, l, 1);
			g_string_append(g, "</li>\n");
			continue;
		}
		const char *tag = l->s.p == P_TITLE ? "h1" : l->s.p == P_HEADING ? "h2" : l->s.p == P_SUBHEADING ? "h3" : "p";
		if (l->s.p == P_MONO) {
			if (!in_pre)
				g_string_append(g, "<pre>");
			in_pre = TRUE;
			line_words(g, l, 1);
			g_string_append_c(g, '\n');
			continue;
		}
		if (!l->items->len) {
			g_string_append(g, "<br>\n");
			continue;
		}
		g_string_append_printf(g, "<%s>", tag);
		line_words(g, l, TRUE);
		g_string_append_printf(g, "</%s>\n", tag);
	}
	g_string_append(g, "</body>\n</html>\n");
	return g_string_free(g, FALSE);
}
