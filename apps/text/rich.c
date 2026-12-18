/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Rich text: a document can carry fonts, sizes, bold, italic, underline and strikethrough,
 * colours, alignment, line spacing, indents and lists, as TextEdit's do, kept as RTF, so a
 * Mac's .rtf opens here and ours open there. A rich document shows the format bar and the
 * ruler along its top; a plain one has neither, and none of this costs it anything.
 *
 * The formatting is tags on the text, each named for what it says, made when first needed:
 *   "rt-b" bold, "rt-i" italic, "rt-u" underlined, "rt-s" struck through,
 *   "rt-f:Inter" a family, "rt-z:14" a size in points, "rt-fg:#rrggbb", "rt-bg:#rrggbb",
 * and over a whole paragraph, its newline too:
 *   "rt-al:1" centred (2 right, 3 justified; left has none), "rt-sp:150" line spacing
 *   (per cent), "rt-in:36,-18,0" the left, first-line and right indents (points, the first
 *   line's from the left one, as RTF's).
 * Text without a tag of a kind has the document's own: the desktop's font at 12 points in
 * the words' colour (so it follows Light and Dark), left, single, not indented. A list is
 * text, as TextEdit's are: "•\t", "–\t" or "1.\t" at the start of a paragraph hung out of
 * its indent. Typed text takes the formatting of the text it follows (or, at the start of
 * a paragraph, of the text after it), or what was chosen with nothing selected. */
#include "text.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef __GLIBC__
#include <langinfo.h>
#endif

#define BASE_SIZE 12.0          /* the document's own size, points */
#define MARGIN_PX 10            /* the view's own margin either side (window.c's) */
#define TAB_PT 36               /* the tab stops: every half inch, as TextEdit's */
#define LIST_PT 36              /* a list's indent; its marker hangs half of it out */
#define RULER_H 28

typedef struct {
	const char *family;     /* interned; NULL: the document's */
	double size;            /* 0: the document's */
	gboolean b, i, u, s;
	char fg[8], bg[8];      /* "#rrggbb", or "" */
} CharFmt;

typedef struct {
	int align;              /* 0 left, 1 centre, 2 right, 3 justified */
	int spacing;            /* per cent */
	int left, first, right; /* points */
} ParaFmt;

static const ParaFmt para_default = {0, 100, 0, 0, 0};

struct Rich {
	GtkTextView *view;
	GtkTextBuffer *buf;
	GtkWidget *bar, *ruler;
	GtkWidget *holder;                  /* the bar in a clip that asks for none of its width (rich_bar) */
	GtkWidget *family, *face, *size, *fg_btn, *bg_btn, *fg_swatch, *bg_swatch, *bold, *italic, *underline;
	GtkWidget *align[4], *spacing_label;
	GPtrArray *families;            /* the font families in the family pop-up, interned */
	gboolean listed;                /* ...all of them (listed once the window is up, or the pointer reaches it) */
	guint list_id;
	int updating, applying, loading;
	gboolean joined;                /* a deletion ran two paragraphs together */
	gboolean typing_set;            /* what's typed next: chosen with nothing selected */
	CharFmt typing;
	ParaFmt tail;                   /* an empty last paragraph's (no character carries it) */
	double ppp;                     /* pixels a point */
	int drag;                       /* the ruler's marker being moved: 0 none, 1 first line, 2 left, 3 right */
	void (*changed)(gpointer);
	gpointer data;
};

/* ---- Units ---- */

static double pixels_per_point(void)
{
	double dpi = gdk_screen_get_resolution(gdk_screen_get_default());
	return (dpi > 0 ? dpi : 96.0) / 72.0;
}

/* Centimetres, unless the place uses inches. */
static gboolean metric(void)
{
#if defined(__GLIBC__) && defined(_NL_MEASUREMENT_MEASUREMENT)
	const char *m = nl_langinfo(_NL_MEASUREMENT_MEASUREMENT);
	return !m || m[0] != 2;
#else
	return TRUE;
#endif
}

/* ---- Tags ---- */

static const char *tag_name(GtkTextTag *t) { return g_object_get_data(G_OBJECT(t), "rt-name"); }

static GtkTextTag *tag_for(Rich *r, const char *name)
{
	GtkTextTagTable *tt = gtk_text_buffer_get_tag_table(r->buf);
	GtkTextTag *t = gtk_text_tag_table_lookup(tt, name);
	if (t)
		return t;
	t = gtk_text_tag_new(name);
	const char *v = strchr(name, ':');
	v = v ? v + 1 : "";
	if (!strcmp(name, "rt-b"))
		g_object_set(t, "weight", PANGO_WEIGHT_BOLD, NULL);
	else if (!strcmp(name, "rt-i"))
		g_object_set(t, "style", PANGO_STYLE_ITALIC, NULL);
	else if (!strcmp(name, "rt-u"))
		g_object_set(t, "underline", PANGO_UNDERLINE_SINGLE, NULL);
	else if (!strcmp(name, "rt-s"))
		g_object_set(t, "strikethrough", TRUE, NULL);
	else if (g_str_has_prefix(name, "rt-f:"))
		g_object_set(t, "family", v, NULL);
	else if (g_str_has_prefix(name, "rt-z:"))
		g_object_set(t, "size-points", g_ascii_strtod(v, NULL), NULL);
	else if (g_str_has_prefix(name, "rt-fg:"))
		g_object_set(t, "foreground", v, NULL);
	else if (g_str_has_prefix(name, "rt-bg:"))
		g_object_set(t, "background", v, NULL);
	else if (g_str_has_prefix(name, "rt-al:")) {
		int a = atoi(v);
		g_object_set(t, "justification", a == 1 ? GTK_JUSTIFY_CENTER : a == 2 ? GTK_JUSTIFY_RIGHT : GTK_JUSTIFY_FILL, NULL);
	} else if (g_str_has_prefix(name, "rt-sp:")) {
		/* (GTK 3's tags have no line height: the lines are spaced apart by the extra instead) */
		int extra = (int)lround(BASE_SIZE * 1.2 * r->ppp * (atoi(v) - 100) / 100.0);
		g_object_set(t, "pixels-inside-wrap", MAX(extra, 0), "pixels-below-lines", MAX(extra, 0) + 1, NULL);
	} else if (g_str_has_prefix(name, "rt-in:")) {
		int l = 0, f = 0, rt = 0;
		sscanf(v, "%d,%d,%d", &l, &f, &rt);
		/* GTK starts the first line at the margin and hangs the others in by a negative indent:
		 * RTF puts the first line at left + first. */
		g_object_set(t, "left-margin", MARGIN_PX + (int)lround((l + MIN(f, 0)) * r->ppp),
			     "indent", (int)lround(f * r->ppp), "right-margin", MARGIN_PX + (int)lround(rt * r->ppp), NULL);
		if (f < 0) {
			/* a hanging list: a stop where the other lines start, then the usual ones */
			PangoTabArray *tabs = pango_tab_array_new(8, TRUE);
			for (int k = 0; k < 8; k++)
				pango_tab_array_set_tab(tabs, k, PANGO_TAB_LEFT, (int)lround((-f + k * TAB_PT) * r->ppp));
			g_object_set(t, "tabs", tabs, NULL);
			pango_tab_array_free(tabs);
		}
	}
	g_object_set_data_full(G_OBJECT(t), "rt-name", g_strdup(name), g_free);
	gtk_text_tag_table_add(tt, t);
	g_object_unref(t);
	return t;
}

/* A kind is a flag ("rt-b") or, ending in ':', a value ("rt-z:"). */
static gboolean of_kind(const char *n, const char *kind)
{
	size_t k = strlen(kind);
	return kind[k - 1] == ':' ? !strncmp(n, kind, k) : !strcmp(n, kind);
}

typedef struct {
	const char *kind;
	GPtrArray *out;
} Collect;

static void collect(GtkTextTag *t, gpointer data)
{
	Collect *c = data;
	const char *n = tag_name(t);
	if (n && (!c->kind || of_kind(n, c->kind)))
		g_ptr_array_add(c->out, t);
}

/* Each tag of a kind (NULL: all of Rich's) taken off the range, then the one named put on. */
static void set_kind(Rich *r, const GtkTextIter *s, const GtkTextIter *e, const char *kind, const char *name)
{
	r->applying++;
	Collect c = {kind, g_ptr_array_new()};
	gtk_text_tag_table_foreach(gtk_text_buffer_get_tag_table(r->buf), collect, &c);
	for (guint i = 0; i < c.out->len; i++)
		if (!name || strcmp(tag_name(c.out->pdata[i]), name))
			gtk_text_buffer_remove_tag(r->buf, c.out->pdata[i], s, e);
	g_ptr_array_free(c.out, TRUE);
	if (name)
		gtk_text_buffer_apply_tag(r->buf, tag_for(r, name), s, e);
	r->applying--;
}

/* ---- Reading and setting formatting ---- */

static const char *intern_family(const char *f)
{
	if (!f || !*f)
		return NULL;
	return g_intern_string(f);
}

static void fmt_parse(const char *n, CharFmt *c, ParaFmt *p)
{
	const char *v = strchr(n, ':');
	v = v ? v + 1 : "";
	if (c) {
		if (!strcmp(n, "rt-b")) c->b = TRUE;
		else if (!strcmp(n, "rt-i")) c->i = TRUE;
		else if (!strcmp(n, "rt-u")) c->u = TRUE;
		else if (!strcmp(n, "rt-s")) c->s = TRUE;
		else if (g_str_has_prefix(n, "rt-f:")) c->family = intern_family(v);
		else if (g_str_has_prefix(n, "rt-z:")) c->size = g_ascii_strtod(v, NULL);
		else if (g_str_has_prefix(n, "rt-fg:")) g_strlcpy(c->fg, v, sizeof c->fg);
		else if (g_str_has_prefix(n, "rt-bg:")) g_strlcpy(c->bg, v, sizeof c->bg);
	}
	if (p) {
		if (g_str_has_prefix(n, "rt-al:")) p->align = atoi(v);
		else if (g_str_has_prefix(n, "rt-sp:")) p->spacing = atoi(v);
		else if (g_str_has_prefix(n, "rt-in:")) sscanf(v, "%d,%d,%d", &p->left, &p->first, &p->right);
	}
}

/* The formatting of the character at the iter (at the end: none). */
static void fmt_at(const GtkTextIter *at, CharFmt *c, ParaFmt *p)
{
	if (c)
		memset(c, 0, sizeof *c);
	if (p)
		*p = para_default;
	if (gtk_text_iter_is_end(at))
		return;
	GSList *tags = gtk_text_iter_get_tags(at);
	for (GSList *l = tags; l; l = l->next) {
		const char *n = tag_name(l->data);
		if (n)
			fmt_parse(n, c, p);
	}
	g_slist_free(tags);
}

static void apply_char(Rich *r, const GtkTextIter *s, const GtkTextIter *e, const CharFmt *c)
{
	char n[160];
	set_kind(r, s, e, "rt-b", c->b ? "rt-b" : NULL);
	set_kind(r, s, e, "rt-i", c->i ? "rt-i" : NULL);
	set_kind(r, s, e, "rt-u", c->u ? "rt-u" : NULL);
	set_kind(r, s, e, "rt-s", c->s ? "rt-s" : NULL);
	if (c->family)
		g_snprintf(n, sizeof n, "rt-f:%s", c->family);
	set_kind(r, s, e, "rt-f:", c->family ? n : NULL);
	char z[G_ASCII_DTOSTR_BUF_SIZE];
	if (c->size > 0)
		g_snprintf(n, sizeof n, "rt-z:%s", g_ascii_formatd(z, sizeof z, "%g", c->size));
	set_kind(r, s, e, "rt-z:", c->size > 0 ? n : NULL);
	if (*c->fg)
		g_snprintf(n, sizeof n, "rt-fg:%s", c->fg);
	set_kind(r, s, e, "rt-fg:", *c->fg ? n : NULL);
	if (*c->bg)
		g_snprintf(n, sizeof n, "rt-bg:%s", c->bg);
	set_kind(r, s, e, "rt-bg:", *c->bg ? n : NULL);
}

static void apply_para(Rich *r, const GtkTextIter *s, const GtkTextIter *e, const ParaFmt *p)
{
	char n[64];
	g_snprintf(n, sizeof n, "rt-al:%d", p->align);
	set_kind(r, s, e, "rt-al:", p->align ? n : NULL);
	g_snprintf(n, sizeof n, "rt-sp:%d", p->spacing);
	set_kind(r, s, e, "rt-sp:", p->spacing != 100 ? n : NULL);
	gboolean in = p->left || p->first || p->right;
	g_snprintf(n, sizeof n, "rt-in:%d,%d,%d", p->left, p->first, p->right);
	set_kind(r, s, e, "rt-in:", in ? n : NULL);
}

/* The whole paragraphs a range touches, each with its newline. */
static void para_bounds(GtkTextIter *s, GtkTextIter *e)
{
	if (gtk_text_iter_compare(s, e) < 0 && gtk_text_iter_starts_line(e))
		gtk_text_iter_backward_char(e);
	gtk_text_iter_set_line_offset(s, 0);
	if (!gtk_text_iter_ends_line(e))
		gtk_text_iter_forward_to_line_end(e);
	if (!gtk_text_iter_is_end(e))
		gtk_text_iter_forward_char(e);
}

static void cursor(Rich *r, GtkTextIter *it)
{
	gtk_text_buffer_get_iter_at_mark(r->buf, it, gtk_text_buffer_get_insert(r->buf));
}

/* Where the formatting shown (and typed) comes from: the character before the cursor, or
 * at the start of a paragraph the one after it. */
static void source_at(const GtkTextIter *at, GtkTextIter *src)
{
	*src = *at;
	if ((gtk_text_iter_starts_line(at) && !gtk_text_iter_ends_line(at)) || gtk_text_iter_is_start(at))
		return;
	gtk_text_iter_backward_char(src);
}

static gboolean in_tail(const GtkTextIter *at)
{
	return gtk_text_iter_is_end(at) && gtk_text_iter_starts_line(at);
}

static void current(Rich *r, CharFmt *c, ParaFmt *p)
{
	GtkTextIter at, src;
	cursor(r, &at);
	if (c) {
		if (r->typing_set)
			*c = r->typing;
		else {
			source_at(&at, &src);
			fmt_at(&src, c, NULL);
		}
	}
	if (p) {
		if (in_tail(&at) && !gtk_text_iter_is_start(&at))
			*p = r->tail;
		else {
			GtkTextIter ps = at;
			gtk_text_iter_set_line_offset(&ps, 0);
			fmt_at(&ps, NULL, p);
			if (gtk_text_iter_is_end(&ps))
				*p = r->tail;
		}
	}
}

static void notify(Rich *r)
{
	gtk_text_buffer_set_modified(r->buf, TRUE);
	if (r->changed)
		r->changed(r->data);
}

static void bar_update(Rich *r);

/* A change to the characters: the selection's, or with nothing selected what's typed next. */
typedef void (*CharEdit)(CharFmt *c, gconstpointer arg);

static void edit_chars(Rich *r, CharEdit fn, gconstpointer arg)
{
	GtkTextIter s, e;
	if (gtk_text_buffer_get_selection_bounds(r->buf, &s, &e)) {
		/* each run as it is, but for the change */
		GtkTextIter a = s;
		while (gtk_text_iter_compare(&a, &e) < 0) {
			GtkTextIter b = a;
			if (!gtk_text_iter_forward_to_tag_toggle(&b, NULL) || gtk_text_iter_compare(&b, &e) > 0)
				b = e;
			CharFmt c;
			fmt_at(&a, &c, NULL);
			fn(&c, arg);
			apply_char(r, &a, &b, &c);
			a = b;
		}
		notify(r);
	} else {
		CharFmt c;
		current(r, &c, NULL);
		fn(&c, arg);
		r->typing = c;
		r->typing_set = TRUE;
	}
	bar_update(r);
}

typedef void (*ParaEdit)(ParaFmt *p, gconstpointer arg);

static void edit_paras(Rich *r, ParaEdit fn, gconstpointer arg)
{
	GtkTextIter s, e;
	gtk_text_buffer_get_selection_bounds(r->buf, &s, &e);
	if (gtk_text_iter_compare(&s, &e) < 0 && gtk_text_iter_starts_line(&e))
		gtk_text_iter_backward_char(&e);
	int l0 = gtk_text_iter_get_line(&s), l1 = gtk_text_iter_get_line(&e);
	for (int l = l0; l <= l1; l++) {
		GtkTextIter a, b;
		gtk_text_buffer_get_iter_at_line(r->buf, &a, l);
		b = a;
		para_bounds(&a, &b);
		if (gtk_text_iter_equal(&a, &b)) {
			/* the empty last paragraph: no character to carry it */
			fn(&r->tail, arg);
			continue;
		}
		ParaFmt p;
		fmt_at(&a, NULL, &p);
		fn(&p, arg);
		apply_para(r, &a, &b, &p);
	}
	notify(r);
	bar_update(r);
	if (r->ruler)
		gtk_widget_queue_draw(r->ruler);
}

/* ---- Typing and deleting ---- */

static void on_insert(GtkTextBuffer *b, GtkTextIter *end, char *text, int len, Rich *r)
{
	(void)b;
	if (r->loading || r->applying || len <= 0)
		return;
	GtkTextIter s = *end;
	gtk_text_iter_backward_chars(&s, (int)g_utf8_strlen(text, len));
	CharFmt c;
	ParaFmt p;
	if (r->typing_set) {
		c = r->typing;
	} else {
		GtkTextIter src;
		if (gtk_text_iter_starts_line(&s) && !gtk_text_iter_is_end(end) && !gtk_text_iter_ends_line(end))
			src = *end;
		else if (!gtk_text_iter_is_start(&s)) {
			src = s;
			gtk_text_iter_backward_char(&src);
		} else
			src = *end;
		fmt_at(&src, &c, NULL);
	}
	/* the paragraph's: from what follows in it, or an empty last paragraph's */
	if (!gtk_text_iter_is_end(end))
		fmt_at(end, NULL, &p);
	else if (gtk_text_iter_starts_line(&s) && !gtk_text_iter_is_start(&s))
		p = r->tail;
	else if (!gtk_text_iter_is_start(&s)) {
		GtkTextIter prev = s;
		gtk_text_iter_backward_char(&prev);
		fmt_at(&prev, NULL, &p);
	} else
		p = r->tail;
	apply_char(r, &s, end, &c);
	apply_para(r, &s, end, &p);
	if (gtk_text_iter_is_end(end) && text[len - 1] == '\n')
		r->tail = p;
	r->typing_set = FALSE;
}

static void on_delete_before(GtkTextBuffer *b, GtkTextIter *s, GtkTextIter *e, Rich *r)
{
	(void)b;
	r->joined = !r->loading && gtk_text_iter_get_line(s) != gtk_text_iter_get_line(e);
}

/* Two paragraphs run together take the first's paragraph formatting. */
static void on_delete_after(GtkTextBuffer *b, GtkTextIter *s, GtkTextIter *e, Rich *r)
{
	(void)b; (void)e;
	if (!r->joined || r->applying)
		return;
	r->joined = FALSE;
	GtkTextIter a = *s, z = *s;
	para_bounds(&a, &z);
	if (gtk_text_iter_equal(&a, &z))
		return;
	ParaFmt p;
	fmt_at(&a, NULL, &p);
	apply_para(r, &a, &z, &p);
}

/* Another's tag of one of Rich's kinds (text pasted with its tags): the others of that kind go. */
static void on_apply_tag(GtkTextBuffer *b, GtkTextTag *t, GtkTextIter *s, GtkTextIter *e, Rich *r)
{
	(void)b;
	const char *n = tag_name(t);
	if (r->applying || r->loading || !n)
		return;
	char kind[8];
	const char *colon = strchr(n, ':');
	g_strlcpy(kind, n, MIN(sizeof kind, (size_t)(colon ? colon - n + 2 : (long)strlen(n) + 1)));
	r->applying++;
	Collect c = {kind, g_ptr_array_new()};
	gtk_text_tag_table_foreach(gtk_text_buffer_get_tag_table(r->buf), collect, &c);
	for (guint i = 0; i < c.out->len; i++)
		if (c.out->pdata[i] != t)
			gtk_text_buffer_remove_tag(r->buf, c.out->pdata[i], s, e);
	g_ptr_array_free(c.out, TRUE);
	r->applying--;
}

static void on_mark_set(GtkTextBuffer *b, GtkTextIter *it, GtkTextMark *m, Rich *r)
{
	(void)it;
	if (m != gtk_text_buffer_get_insert(b) || r->loading)
		return;
	r->typing_set = FALSE;
	bar_update(r);
	if (r->ruler)
		gtk_widget_queue_draw(r->ruler);
}

/* ---- Lists ---- */

/* The list marker a paragraph starts with: its kind (1 •, 2 –, 3 numbered), its length in
 * characters and its number; 0 if none. */
static int list_at(GtkTextIter *line, int *len, int *num)
{
	GtkTextIter a = *line;
	gunichar ch = gtk_text_iter_get_char(&a);
	int kind = 0, n = 0, chars = 0;
	if (ch == 0x2022 || ch == 0x2013) {
		kind = ch == 0x2022 ? 1 : 2;
		chars = 1;
		gtk_text_iter_forward_char(&a);
	} else {
		while (g_unichar_isdigit(ch) && chars < 4) {
			n = n * 10 + (int)g_unichar_digit_value(ch);
			chars++;
			gtk_text_iter_forward_char(&a);
			ch = gtk_text_iter_get_char(&a);
		}
		if (!chars || ch != '.')
			return 0;
		kind = 3;
		chars++;
		gtk_text_iter_forward_char(&a);
	}
	if (gtk_text_iter_get_char(&a) != '\t')
		return 0;
	if (len)
		*len = chars + 1;
	if (num)
		*num = n;
	return kind;
}

static void marker(int kind, int n, char *out, size_t size)
{
	if (kind == 1)
		g_strlcpy(out, "•\t", size);
	else if (kind == 2)
		g_strlcpy(out, "–\t", size);
	else
		g_snprintf(out, size, "%d.\t", n);
}

static void set_list(Rich *r, int kind)
{
	GtkTextIter s, e;
	gtk_text_buffer_get_selection_bounds(r->buf, &s, &e);
	if (gtk_text_iter_compare(&s, &e) < 0 && gtk_text_iter_starts_line(&e))
		gtk_text_iter_backward_char(&e);
	int l0 = gtk_text_iter_get_line(&s), l1 = gtk_text_iter_get_line(&e);
	gtk_text_buffer_begin_user_action(r->buf);
	for (int l = l0, n = 1; l <= l1; l++, n++) {
		GtkTextIter a, z;
		gtk_text_buffer_get_iter_at_line(r->buf, &a, l);
		int len;
		if (list_at(&a, &len, NULL)) {
			z = a;
			gtk_text_iter_forward_chars(&z, len);
			gtk_text_buffer_delete(r->buf, &a, &z);
		}
		if (kind) {
			char m[16];
			marker(kind, n, m, sizeof m);
			gtk_text_buffer_get_iter_at_line(r->buf, &a, l);
			gtk_text_buffer_insert(r->buf, &a, m, -1);
		}
		gtk_text_buffer_get_iter_at_line(r->buf, &a, l);
		z = a;
		para_bounds(&a, &z);
		ParaFmt p;
		fmt_at(&a, NULL, &p);
		p.left = kind ? LIST_PT : 0;
		p.first = kind ? -LIST_PT / 2 : 0;
		if (gtk_text_iter_equal(&a, &z))
			r->tail = p;
		else
			apply_para(r, &a, &z, &p);
	}
	gtk_text_buffer_end_user_action(r->buf);
	notify(r);
	bar_update(r);
	if (r->ruler)
		gtk_widget_queue_draw(r->ruler);
}

/* Return in a list: the next item, or on an empty one, the end of the list. */
static gboolean list_return(Rich *r)
{
	GtkTextIter at, line;
	if (gtk_text_buffer_get_selection_bounds(r->buf, NULL, NULL))
		return FALSE;
	cursor(r, &at);
	line = at;
	gtk_text_iter_set_line_offset(&line, 0);
	int len, num, kind = list_at(&line, &len, &num);
	if (!kind || gtk_text_iter_get_line_offset(&at) < len)
		return FALSE;
	GtkTextIter end = at;
	if (!gtk_text_iter_ends_line(&end))
		gtk_text_iter_forward_to_line_end(&end);
	if (gtk_text_iter_get_line_offset(&end) == len) {
		set_list(r, 0);
		return TRUE;
	}
	char m[24];
	m[0] = '\n';
	marker(kind, num + 1, m + 1, sizeof m - 1);
	gtk_text_buffer_begin_user_action(r->buf);
	gtk_text_buffer_insert_interactive_at_cursor(r->buf, m, -1, TRUE);
	gtk_text_buffer_end_user_action(r->buf);
	gtk_text_view_scroll_mark_onscreen(r->view, gtk_text_buffer_get_insert(r->buf));
	return TRUE;
}

/* ---- Commands ---- */

static void ed_flag(CharFmt *c, gconstpointer arg)
{
	char k = *(const char *)arg;
	gboolean *f = k == 'b' ? &c->b : k == 'i' ? &c->i : k == 'u' ? &c->u : &c->s;
	*f = !*f;
}

static void ed_family(CharFmt *c, gconstpointer arg) { c->family = arg; }

static void ed_size(CharFmt *c, gconstpointer arg)
{
	double z = *(const double *)arg;
	c->size = fabs(z - BASE_SIZE) < 0.01 ? 0 : z;
}

static const double sizes[] = {9, 10, 11, 12, 13, 14, 18, 24, 36, 48, 64, 72, 96, 144};

static void ed_step(CharFmt *c, gconstpointer arg)
{
	int dir = *(const int *)arg;
	double z = c->size > 0 ? c->size : BASE_SIZE, to = z;
	if (dir > 0) {
		for (guint i = 0; i < G_N_ELEMENTS(sizes); i++)
			if (sizes[i] > z + 0.01) {
				to = sizes[i];
				break;
			}
	} else {
		for (int i = G_N_ELEMENTS(sizes) - 1; i >= 0; i--)
			if (sizes[i] < z - 0.01) {
				to = sizes[i];
				break;
			}
	}
	ed_size(c, &to);
}

static void ed_fg(CharFmt *c, gconstpointer arg) { g_strlcpy(c->fg, arg, sizeof c->fg); }
static void ed_bg(CharFmt *c, gconstpointer arg) { g_strlcpy(c->bg, arg, sizeof c->bg); }

static void ed_face(CharFmt *c, gconstpointer arg)
{
	int f = *(const int *)arg;    /* 0 regular, 1 italic, 2 bold, 3 bold italic */
	c->i = (f & 1) != 0;
	c->b = (f & 2) != 0;
}

typedef struct {
	double size;
	gboolean bold, mono;
} Style;

static const Style styles[] = {{24, TRUE, FALSE}, {18, TRUE, FALSE}, {14, TRUE, FALSE}, {BASE_SIZE, FALSE, FALSE}, {11, FALSE, TRUE}};
static const char *const style_names[] = {"Title", "Heading", "Subheading", "Body", "Monospaced"};

static void ed_style(CharFmt *c, gconstpointer arg)
{
	const Style *st = arg;
	ed_size(c, &st->size);
	c->b = st->bold;
	c->family = st->mono ? intern_family(settings.mono_font) : NULL;
}

static void pe_align(ParaFmt *p, gconstpointer arg) { p->align = *(const int *)arg; }
static void pe_spacing(ParaFmt *p, gconstpointer arg) { p->spacing = *(const int *)arg; }

static void style_paragraphs(Rich *r, const Style *st)
{
	GtkTextIter s, e, keep_s, keep_e;
	gboolean sel = gtk_text_buffer_get_selection_bounds(r->buf, &keep_s, &keep_e);
	s = keep_s;
	e = keep_e;
	para_bounds(&s, &e);
	if (gtk_text_iter_equal(&s, &e)) {
		edit_chars(r, ed_style, st);
		return;
	}
	/* the whole paragraphs, then the selection as it was */
	GtkTextMark *ms = gtk_text_buffer_create_mark(r->buf, NULL, &keep_s, TRUE);
	GtkTextMark *me = gtk_text_buffer_create_mark(r->buf, NULL, &keep_e, FALSE);
	gtk_text_buffer_select_range(r->buf, &e, &s);
	edit_chars(r, ed_style, st);
	gtk_text_buffer_get_iter_at_mark(r->buf, &s, ms);
	gtk_text_buffer_get_iter_at_mark(r->buf, &e, me);
	if (sel)
		gtk_text_buffer_select_range(r->buf, &e, &s);
	else
		gtk_text_buffer_place_cursor(r->buf, &s);
	gtk_text_buffer_delete_mark(r->buf, ms);
	gtk_text_buffer_delete_mark(r->buf, me);
	/* what's typed next there looks the same */
	current(r, &r->typing, NULL);
	ed_style(&r->typing, st);
	r->typing_set = TRUE;
	bar_update(r);
}

void rich_command(Rich *r, const char *what)
{
	static const int left = 0, centre = 1, right = 2, justify = 3, up = 1, down = -1;
	if (!strcmp(what, "bold"))
		edit_chars(r, ed_flag, "b");
	else if (!strcmp(what, "italic"))
		edit_chars(r, ed_flag, "i");
	else if (!strcmp(what, "underline"))
		edit_chars(r, ed_flag, "u");
	else if (!strcmp(what, "strikethrough"))
		edit_chars(r, ed_flag, "s");
	else if (!strcmp(what, "bigger"))
		edit_chars(r, ed_step, &up);
	else if (!strcmp(what, "smaller"))
		edit_chars(r, ed_step, &down);
	else if (!strcmp(what, "left"))
		edit_paras(r, pe_align, &left);
	else if (!strcmp(what, "centre"))
		edit_paras(r, pe_align, &centre);
	else if (!strcmp(what, "right"))
		edit_paras(r, pe_align, &right);
	else if (!strcmp(what, "justify"))
		edit_paras(r, pe_align, &justify);
	else if (!strcmp(what, "bullets"))
		set_list(r, 1);
	else if (!strcmp(what, "numbers"))
		set_list(r, 3);
	else if (!strcmp(what, "no-list"))
		set_list(r, 0);
}

/* The font chooser's choice, for the selection (or what's typed next). */
void rich_set_font(Rich *r, const char *family, double size)
{
	const char *f = intern_family(family);
	g_autofree char *desk = NULL;
	g_object_get(gtk_settings_get_default(), "gtk-font-name", &desk, NULL);
	PangoFontDescription *fd = pango_font_description_from_string(desk ? desk : "Sans");
	if (f && pango_font_description_get_family(fd) && !g_ascii_strcasecmp(f, pango_font_description_get_family(fd)))
		f = NULL;
	pango_font_description_free(fd);
	edit_chars(r, ed_family, f);
	if (size > 0)
		edit_chars(r, ed_size, &size);
}

gboolean rich_key(Rich *r, GdkEventKey *e)
{
	if ((e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter) &&
	    !(e->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SUPER_MASK)))
		return list_return(r);
	return FALSE;
}

/* ---- The format bar ---- */

static void swatch_colour(GtkWidget *w, const char *hex, gboolean background, cairo_t *cr)
{
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	GdkRGBA c;
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	if (!*hex) {
		if (background) {
			/* none: white, struck through in red, as the Mac shows it */
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_rectangle(cr, 0.5, 0.5, W - 1, H - 1);
			cairo_fill_preserve(cr);
			cairo_set_source_rgba(cr, 0, 0, 0, 0.3);
			cairo_set_line_width(cr, 1);
			cairo_stroke(cr);
			cairo_set_source_rgb(cr, 0.85, 0.15, 0.1);
			cairo_set_line_width(cr, 1.5);
			cairo_move_to(cr, W - 2, 2);
			cairo_line_to(cr, 2, H - 2);
			cairo_stroke(cr);
			return;
		}
		if (!gtk_style_context_lookup_color(sc, "g4_text", &c))
			gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &c);
	} else
		gdk_rgba_parse(&c, hex);
	gdk_cairo_set_source_rgba(cr, &c);
	cairo_rectangle(cr, 0.5, 0.5, W - 1, H - 1);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 0.6);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
}

static gboolean draw_swatch(GtkWidget *w, cairo_t *cr, Rich *r)
{
	CharFmt c;
	current(r, &c, NULL);
	gboolean bg = w == r->bg_swatch;
	swatch_colour(w, bg ? c.bg : c.fg, bg, cr);
	return TRUE;
}

/* A pop-up's choices: flat buttons in a column, each calling back with its number. */
typedef void (*Chosen)(Rich *r, int i);

static void on_choice(GtkButton *b, Rich *r)
{
	Chosen fn = g_object_get_data(G_OBJECT(b), "rt-chosen");
	GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
	if (pop)
		gtk_popover_popdown(GTK_POPOVER(pop));
	fn(r, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "rt-index")));
	gtk_widget_grab_focus(GTK_WIDGET(r->view));
}

static GtkWidget *choices(Rich *r, GtkWidget *button, const char *const *labels, int n, Chosen fn)
{
	GtkWidget *pop = gtk_popover_new(button);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	for (int i = 0; i < n; i++) {
		GtkWidget *b = gtk_button_new_with_label(labels[i]);
		gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
		gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(b)), GTK_ALIGN_START);
		g_object_set_data(G_OBJECT(b), "rt-chosen", (gpointer)fn);
		g_object_set_data(G_OBJECT(b), "rt-index", GINT_TO_POINTER(i));
		g_signal_connect(b, "clicked", G_CALLBACK(on_choice), r);
		gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
	}
	gtk_widget_show_all(box);
	gtk_container_add(GTK_CONTAINER(pop), box);
	gtk_menu_button_set_popover(GTK_MENU_BUTTON(button), pop);
	return pop;
}

static void chose_style(Rich *r, int i) { style_paragraphs(r, &styles[i]); }

static const int spacings[] = {100, 115, 150, 200};
static const char *const spacing_names[] = {"1.0", "1.15", "1.5", "2.0"};
static void chose_spacing(Rich *r, int i) { edit_paras(r, pe_spacing, &spacings[i]); }

static void chose_list(Rich *r, int i) { set_list(r, i); }

/* TextEdit's crayons, and "none" for the background */
static const char *const crayons[] = {
	"#000000", "#434343", "#808080", "#c0c0c0", "#ffffff", "#ff2600", "#ff9300", "#fffb00",
	"#00f900", "#00a9a7", "#0433ff", "#942192", "#ff40ff", "#941100", "#945200", "#005493",
};

static void on_crayon(GtkButton *b, Rich *r)
{
	const char *hex = g_object_get_data(G_OBJECT(b), "rt-colour");
	gboolean bg = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "rt-bg"));
	GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
	if (pop)
		gtk_popover_popdown(GTK_POPOVER(pop));
	/* black words are the document's own (so they follow Dark), as white backgrounds are none */
	if (!bg && !strcmp(hex, "#000000"))
		hex = "";
	edit_chars(r, bg ? ed_bg : ed_fg, hex);
	gtk_widget_queue_draw(bg ? r->bg_swatch : r->fg_swatch);
	gtk_widget_grab_focus(GTK_WIDGET(r->view));
}

static gboolean draw_crayon(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	swatch_colour(w, g_object_get_data(G_OBJECT(w), "rt-colour"), TRUE, cr);
	return TRUE;
}

static void on_other_colour(GtkButton *b, Rich *r)
{
	gboolean bg = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "rt-bg"));
	GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
	if (pop)
		gtk_popover_popdown(GTK_POPOVER(pop));
	GtkWidget *dlg = gtk_color_chooser_dialog_new(bg ? "Background Colour" : "Text Colour",
						      GTK_WINDOW(gtk_widget_get_toplevel(r->bar)));
	gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(dlg), FALSE);
	if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
		GdkRGBA c;
		gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dlg), &c);
		char hex[8];
		g_snprintf(hex, sizeof hex, "#%02x%02x%02x", (int)lround(c.red * 255), (int)lround(c.green * 255),
			   (int)lround(c.blue * 255));
		edit_chars(r, bg ? ed_bg : ed_fg, hex);
	}
	gtk_widget_destroy(dlg);
	gtk_widget_queue_draw(bg ? r->bg_swatch : r->fg_swatch);
}

static GtkWidget *colour_button(Rich *r, gboolean bg, GtkWidget **swatch)
{
	GtkWidget *mb = gtk_menu_button_new();
	gtk_widget_set_tooltip_text(mb, bg ? "Background colour" : "Text colour");
	*swatch = gtk_drawing_area_new();
	gtk_widget_set_size_request(*swatch, 18, 13);
	gtk_widget_set_valign(*swatch, GTK_ALIGN_CENTER);
	g_signal_connect(*swatch, "draw", G_CALLBACK(draw_swatch), r);
	gtk_container_add(GTK_CONTAINER(mb), *swatch);

	GtkWidget *pop = gtk_popover_new(mb);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 4);
	for (guint i = 0; i < G_N_ELEMENTS(crayons); i++) {
		GtkWidget *b = gtk_button_new();
		gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
		GtkWidget *sw = gtk_drawing_area_new();
		gtk_widget_set_size_request(sw, 20, 16);
		g_object_set_data(G_OBJECT(sw), "rt-colour", (gpointer)crayons[i]);
		g_signal_connect(sw, "draw", G_CALLBACK(draw_crayon), NULL);
		gtk_container_add(GTK_CONTAINER(b), sw);
		g_object_set_data(G_OBJECT(b), "rt-colour", (gpointer)crayons[i]);
		g_object_set_data(G_OBJECT(b), "rt-bg", GINT_TO_POINTER(bg));
		g_signal_connect(b, "clicked", G_CALLBACK(on_crayon), r);
		gtk_grid_attach(GTK_GRID(grid), b, i % 8, i / 8, 1, 1);
	}
	gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 0);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	if (bg) {
		GtkWidget *none = gtk_button_new_with_label("No Colour");
		g_object_set_data(G_OBJECT(none), "rt-colour", (gpointer)"");
		g_object_set_data(G_OBJECT(none), "rt-bg", GINT_TO_POINTER(TRUE));
		g_signal_connect(none, "clicked", G_CALLBACK(on_crayon), r);
		gtk_box_pack_start(GTK_BOX(row), none, FALSE, FALSE, 0);
	}
	GtkWidget *other = gtk_button_new_with_label("Other…");
	g_object_set_data(G_OBJECT(other), "rt-bg", GINT_TO_POINTER(bg));
	g_signal_connect(other, "clicked", G_CALLBACK(on_other_colour), r);
	gtk_box_pack_end(GTK_BOX(row), other, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
	gtk_widget_show_all(box);
	gtk_container_add(GTK_CONTAINER(pop), box);
	gtk_menu_button_set_popover(GTK_MENU_BUTTON(mb), pop);
	return mb;
}

static gint by_name(gconstpointer a, gconstpointer b)
{
	return g_utf8_collate(*(const char *const *)a, *(const char *const *)b);
}

/* Every family, once: listing them costs a G4 a moment, so a window starts with only the
 * one it shows, and the rest come once it's up (when nothing else is waiting), or sooner
 * if the pointer reaches the pop-up first. */
static void fill_families(Rich *r)
{
	if (r->listed)
		return;
	r->listed = TRUE;
	if (r->list_id) {
		g_source_remove(r->list_id);
		r->list_id = 0;
	}
	PangoFontFamily **fams = NULL;
	int n = 0;
	pango_context_list_families(gtk_widget_get_pango_context(r->family), &fams, &n);
	GPtrArray *had = r->families;
	r->families = g_ptr_array_new();
	for (int i = 0; i < n; i++) {
		const char *name = pango_font_family_get_name(fams[i]);
		/* fontconfig's own aliases aren't families anyone chose */
		if (name[0] == '.' || !strcmp(name, "Sans") || !strcmp(name, "Serif") || !strcmp(name, "Monospace") ||
		    !strcmp(name, "System-ui"))
			continue;
		g_ptr_array_add(r->families, (gpointer)g_intern_string(name));
	}
	g_free(fams);
	/* (and a document's own families this computer hasn't got) */
	for (guint i = 0; i < had->len; i++) {
		gboolean found = FALSE;
		for (guint k = 0; k < r->families->len && !found; k++)
			found = r->families->pdata[k] == had->pdata[i];
		if (!found)
			g_ptr_array_add(r->families, had->pdata[i]);
	}
	g_ptr_array_free(had, TRUE);
	g_ptr_array_sort(r->families, by_name);
	r->updating++;
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(r->family));
	for (guint i = 0; i < r->families->len; i++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(r->family), r->families->pdata[i]);
	r->updating--;
	bar_update(r);
}

static gboolean list_later(gpointer data)
{
	Rich *r = data;
	r->list_id = 0;
	fill_families(r);
	return G_SOURCE_REMOVE;
}

static gboolean near_families(GtkWidget *w, GdkEvent *e, Rich *r)
{
	(void)w; (void)e;
	fill_families(r);
	return FALSE;
}

static void watch_button(GtkWidget *w, gpointer data)
{
	if (GTK_IS_TOGGLE_BUTTON(w)) {
		g_signal_connect(w, "enter-notify-event", G_CALLBACK(near_families), data);
		g_signal_connect(w, "focus-in-event", G_CALLBACK(near_families), data);
	}
}

static const char *desktop_family(void)
{
	g_autofree char *name = NULL;
	g_object_get(gtk_settings_get_default(), "gtk-font-name", &name, NULL);
	PangoFontDescription *fd = pango_font_description_from_string(name ? name : "Sans");
	const char *f = g_intern_string(pango_font_description_get_family(fd) ? pango_font_description_get_family(fd) : "Sans");
	pango_font_description_free(fd);
	return f;
}

static void on_family(GtkComboBox *cb, Rich *r)
{
	if (r->updating)
		return;
	int i = gtk_combo_box_get_active(cb);
	if (i < 0)
		return;
	const char *f = r->families->pdata[i];
	edit_chars(r, ed_family, f == desktop_family() ? NULL : f);
	gtk_widget_grab_focus(GTK_WIDGET(r->view));
}

static void on_face(GtkComboBox *cb, Rich *r)
{
	if (r->updating)
		return;
	int f = gtk_combo_box_get_active(cb);
	if (f >= 0)
		edit_chars(r, ed_face, &f);
	gtk_widget_grab_focus(GTK_WIDGET(r->view));
}

static void size_from(Rich *r, const char *text, gboolean focus)
{
	double z = g_ascii_strtod(text, NULL);
	if (z >= 4 && z <= 400) {
		edit_chars(r, ed_size, &z);
		if (focus)
			gtk_widget_grab_focus(GTK_WIDGET(r->view));
	} else
		bar_update(r);
}

static void on_size(GtkComboBox *cb, Rich *r)
{
	if (r->updating || gtk_combo_box_get_active(cb) < 0)
		return;
	g_autofree char *t = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(cb));
	size_from(r, t, TRUE);
}

static void on_size_entry(GtkEntry *e, Rich *r) { size_from(r, gtk_entry_get_text(e), TRUE); }

static void on_flag(GtkToggleButton *b, Rich *r)
{
	if (r->updating)
		return;
	rich_command(r, GTK_WIDGET(b) == r->bold ? "bold" : GTK_WIDGET(b) == r->italic ? "italic" : "underline");
	gtk_widget_grab_focus(GTK_WIDGET(r->view));
}

static void on_align(GtkToggleButton *b, Rich *r)
{
	if (r->updating)
		return;
	static const char *const cmds[] = {"left", "centre", "right", "justify"};
	for (int i = 0; i < 4; i++)
		if (r->align[i] == GTK_WIDGET(b))
			rich_command(r, cmds[i]);
	gtk_widget_grab_focus(GTK_WIDGET(r->view));
}

static void bar_update(Rich *r)
{
	if (!r->bar)
		return;
	CharFmt c;
	ParaFmt p;
	current(r, &c, &p);
	r->updating++;
	const char *fam = c.family ? c.family : desktop_family();
	int fi = -1;
	for (guint i = 0; i < r->families->len; i++)
		if (r->families->pdata[i] == fam)
			fi = (int)i;
	if (fi < 0) {
		/* a family this computer hasn't got (from a Mac's document): named all the same */
		g_ptr_array_add(r->families, (gpointer)fam);
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(r->family), fam);
		fi = (int)r->families->len - 1;
	}
	gtk_combo_box_set_active(GTK_COMBO_BOX(r->family), fi);
	gtk_combo_box_set_active(GTK_COMBO_BOX(r->face), (c.i ? 1 : 0) | (c.b ? 2 : 0));
	char z[G_ASCII_DTOSTR_BUF_SIZE];
	g_ascii_formatd(z, sizeof z, "%g", c.size > 0 ? c.size : BASE_SIZE);
	GtkEntry *se = GTK_ENTRY(gtk_bin_get_child(GTK_BIN(r->size)));
	if (!gtk_widget_has_focus(GTK_WIDGET(se)))
		gtk_entry_set_text(se, z);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->bold), c.b);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->italic), c.i);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->underline), c.u);
	for (int i = 0; i < 4; i++)
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(r->align[i]), p.align == i);
	char sp[16];
	g_snprintf(sp, sizeof sp, "%d.%02d", p.spacing / 100, p.spacing % 100);
	if (sp[strlen(sp) - 1] == '0' && sp[strlen(sp) - 2] != '.')
		sp[strlen(sp) - 1] = 0;
	gtk_label_set_text(GTK_LABEL(r->spacing_label), sp);
	gtk_widget_queue_draw(r->fg_swatch);
	gtk_widget_queue_draw(r->bg_swatch);
	r->updating--;
}

static GtkWidget *glyph_toggle(Rich *r, const char *markup, const char *tip)
{
	GtkWidget *b = gtk_toggle_button_new();
	GtkWidget *l = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(l), markup);
	gtk_container_add(GTK_CONTAINER(b), l);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_size_request(b, 26, -1);
	g_signal_connect(b, "toggled", G_CALLBACK(on_flag), r);
	return b;
}

static GtkWidget *popup_button(const char *label, const char *icon, const char *tip)
{
	GtkWidget *mb = gtk_menu_button_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
	if (icon)
		gtk_box_pack_start(GTK_BOX(box), gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU), FALSE, FALSE, 0);
	if (label)
		gtk_box_pack_start(GTK_BOX(box), gtk_label_new(label), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_image_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_MENU), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(mb), box);
	gtk_widget_set_tooltip_text(mb, tip);
	return mb;
}

static GtkWidget *linked(void)
{
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(b), "linked");
	return b;
}

static void build_bar(Rich *r)
{
	GtkWidget *bar = r->bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "g4-toolbar");
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "format-bar");

	GtkWidget *para = popup_button("¶", NULL, "Paragraph styles");
	choices(r, para, style_names, G_N_ELEMENTS(style_names), chose_style);
	gtk_box_pack_start(GTK_BOX(bar), para, FALSE, FALSE, 0);

	r->family = gtk_combo_box_text_new();
	gtk_widget_set_tooltip_text(r->family, "Font");
	GList *cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(r->family));
	if (cells)
		g_object_set(cells->data, "ellipsize", PANGO_ELLIPSIZE_END, "width-chars", 11, "max-width-chars", 11, NULL);
	g_list_free(cells);
	r->families = g_ptr_array_new();
	gtk_container_forall(GTK_CONTAINER(r->family), watch_button, r);
	r->list_id = g_timeout_add_full(G_PRIORITY_LOW, 400, list_later, r, NULL);
	g_signal_connect(r->family, "changed", G_CALLBACK(on_family), r);
	gtk_box_pack_start(GTK_BOX(bar), r->family, FALSE, FALSE, 0);

	r->face = gtk_combo_box_text_new();
	gtk_widget_set_tooltip_text(r->face, "Typeface");
	static const char *const faces[] = {"Regular", "Italic", "Bold", "Bold Italic"};
	for (guint i = 0; i < G_N_ELEMENTS(faces); i++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(r->face), faces[i]);
	cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(r->face));
	if (cells)
		g_object_set(cells->data, "ellipsize", PANGO_ELLIPSIZE_END, "width-chars", 7, "max-width-chars", 9, NULL);
	g_list_free(cells);
	g_signal_connect(r->face, "changed", G_CALLBACK(on_face), r);
	gtk_box_pack_start(GTK_BOX(bar), r->face, FALSE, FALSE, 0);

	r->size = gtk_combo_box_text_new_with_entry();
	gtk_widget_set_tooltip_text(r->size, "Size");
	for (guint i = 0; i < G_N_ELEMENTS(sizes); i++) {
		char z[8];
		g_snprintf(z, sizeof z, "%g", sizes[i]);
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(r->size), z);
	}
	GtkWidget *se = gtk_bin_get_child(GTK_BIN(r->size));
	gtk_entry_set_width_chars(GTK_ENTRY(se), 3);
	gtk_entry_set_max_width_chars(GTK_ENTRY(se), 3);
	g_signal_connect(r->size, "changed", G_CALLBACK(on_size), r);
	g_signal_connect(se, "activate", G_CALLBACK(on_size_entry), r);
	gtk_box_pack_start(GTK_BOX(bar), r->size, FALSE, FALSE, 0);

	GtkWidget *colours = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	r->fg_btn = colour_button(r, FALSE, &r->fg_swatch);
	r->bg_btn = colour_button(r, TRUE, &r->bg_swatch);
	gtk_box_pack_start(GTK_BOX(colours), r->fg_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(colours), r->bg_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), colours, FALSE, FALSE, 0);

	GtkWidget *flags = linked();
	r->bold = glyph_toggle(r, "<b>B</b>", "Bold");
	r->italic = glyph_toggle(r, "<i>I</i>", "Italic");
	r->underline = glyph_toggle(r, "<u>U</u>", "Underline");
	gtk_box_pack_start(GTK_BOX(flags), r->bold, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(flags), r->italic, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(flags), r->underline, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), flags, FALSE, FALSE, 0);

	GtkWidget *align = linked();
	gtk_style_context_add_class(gtk_widget_get_style_context(align), "g4-segmented");
	static const char *const icons[] = {"format-justify-left-symbolic", "format-justify-center-symbolic",
					    "format-justify-right-symbolic", "format-justify-fill-symbolic"};
	static const char *const tips[] = {"Align left", "Centre", "Align right", "Justify"};
	for (int i = 0; i < 4; i++) {
		r->align[i] = gtk_toggle_button_new();
		gtk_container_add(GTK_CONTAINER(r->align[i]), gtk_image_new_from_icon_name(icons[i], GTK_ICON_SIZE_MENU));
		gtk_widget_set_tooltip_text(r->align[i], tips[i]);
		g_signal_connect(r->align[i], "toggled", G_CALLBACK(on_align), r);
		gtk_box_pack_start(GTK_BOX(align), r->align[i], FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(bar), align, FALSE, FALSE, 0);

	GtkWidget *spacing = gtk_menu_button_new();
	GtkWidget *sbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
	r->spacing_label = gtk_label_new("1.0");
	gtk_label_set_width_chars(GTK_LABEL(r->spacing_label), 4);
	gtk_box_pack_start(GTK_BOX(sbox), r->spacing_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(sbox), gtk_image_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_MENU), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(spacing), sbox);
	gtk_widget_set_tooltip_text(spacing, "Line spacing");
	choices(r, spacing, spacing_names, G_N_ELEMENTS(spacing_names), chose_spacing);
	gtk_box_pack_start(GTK_BOX(bar), spacing, FALSE, FALSE, 0);

	GtkWidget *list = popup_button(NULL, "view-list-bullet-symbolic", "Lists");
	static const char *const lists[] = {"None", "•  Bullets", "–  Dashes", "1.  Numbers"};
	choices(r, list, lists, G_N_ELEMENTS(lists), chose_list);
	gtk_box_pack_start(GTK_BOX(bar), list, FALSE, FALSE, 0);

	/* each control its own height, centred in the bar */
	GList *kids = gtk_container_get_children(GTK_CONTAINER(bar));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_set_valign(l->data, GTK_ALIGN_CENTER);
	g_list_free(kids);
	/* (none of the bar takes the focus from the text, but the size's field) */
	GtkWidget *keep[] = {para, r->fg_btn, r->bg_btn, r->bold, r->italic, r->underline, spacing, list,
			     r->align[0], r->align[1], r->align[2], r->align[3]};
	for (guint i = 0; i < G_N_ELEMENTS(keep); i++)
		gtk_widget_set_can_focus(keep[i], FALSE);
	gtk_widget_show_all(bar);
}

/* ---- The ruler ---- */

static void ruler_geometry(Rich *r, double *x0, double *x1)
{
	*x0 = MARGIN_PX;
	*x1 = gtk_widget_get_allocated_width(GTK_WIDGET(r->view)) - MARGIN_PX;
}

static void triangle_down(cairo_t *cr, double x, double y, double w, double h)
{
	cairo_move_to(cr, x - w / 2, y);
	cairo_line_to(cr, x + w / 2, y);
	cairo_line_to(cr, x, y + h);
	cairo_close_path(cr);
	cairo_fill(cr);
}

static gboolean ruler_draw(GtkWidget *w, cairo_t *cr, Rich *r)
{
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	gtk_render_background(sc, cr, 0, 0, W, H);
	gtk_render_frame(sc, cr, 0, 0, W, H);
	GdkRGBA ink, mark;
	if (!gtk_style_context_lookup_color(sc, "g4_text_secondary", &ink))
		gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &ink);
	if (!gtk_style_context_lookup_color(sc, "g4_glyph", &mark))
		mark = ink;
	double x0, x1;
	ruler_geometry(r, &x0, &x1);
	gboolean cm = metric();
	double unit = cm ? r->ppp * 72.0 / 2.54 : r->ppp * 72.0;
	int sub = cm ? 4 : 8;
	double base = 14.5;

	/* the scale: a line, the ticks hanging under it, the numbers beside the long ones */
	gdk_cairo_set_source_rgba(cr, &ink);
	cairo_set_line_width(cr, 1);
	cairo_move_to(cr, 0, base);
	cairo_line_to(cr, W, base);
	cairo_stroke(cr);
	PangoLayout *pl = gtk_widget_create_pango_layout(w, NULL);
	PangoFontDescription *fd = pango_font_description_from_string("8");
	pango_font_description_set_absolute_size(fd, 9 * PANGO_SCALE);
	pango_layout_set_font_description(pl, fd);
	pango_font_description_free(fd);
	for (int k = 0;; k++) {
		double x = floor(x0 + k * unit / sub) + 0.5;
		if (x > W)
			break;
		double len = k % sub == 0 ? H - base - 1 : k % (sub / 2) == 0 ? 5 : 3;
		cairo_move_to(cr, x, base);
		cairo_line_to(cr, x, base + len);
		cairo_stroke(cr);
		if (k % sub == 0) {
			char n[8];
			g_snprintf(n, sizeof n, "%d", k / sub);
			pango_layout_set_text(pl, n, -1);
			cairo_move_to(cr, x + 2, base + 1);
			pango_cairo_show_layout(cr, pl);
		}
	}
	g_object_unref(pl);

	/* the paragraph's tab stops, and its indents */
	ParaFmt p;
	current(r, NULL, &p);
	gdk_cairo_set_source_rgba(cr, &mark);
	double origin = x0 + (p.left + MIN(p.first, 0)) * r->ppp;
	double t0 = p.first < 0 ? -p.first : TAB_PT;
	for (double t = t0; origin + t * r->ppp < x1 - 4; t += TAB_PT) {
		double x = floor(origin + t * r->ppp) + 0.5;
		cairo_move_to(cr, x, 4);
		cairo_line_to(cr, x + 6, 8);
		cairo_line_to(cr, x, 12);
		cairo_close_path(cr);
		cairo_fill(cr);
	}
	double left = x0 + p.left * r->ppp, first = x0 + (p.left + p.first) * r->ppp, right = x1 - p.right * r->ppp;
	cairo_rectangle(cr, floor(first) - 4, 1, 9, 2.5);
	cairo_fill(cr);
	triangle_down(cr, floor(left) + 0.5, 5, 10, 7);
	triangle_down(cr, floor(right) + 0.5, 5, 10, 7);
	return TRUE;
}

static int ruler_hit(Rich *r, double x, double y)
{
	if (y > 15)
		return 0;
	ParaFmt p;
	current(r, NULL, &p);
	double x0, x1;
	ruler_geometry(r, &x0, &x1);
	double left = x0 + p.left * r->ppp, first = x0 + (p.left + p.first) * r->ppp, right = x1 - p.right * r->ppp;
	if (fabs(x - right) <= 6)
		return 3;
	if (y < 4.5 && fabs(x - first) <= 6)
		return 1;
	if (fabs(x - left) <= 6)
		return 2;
	if (fabs(x - first) <= 6)
		return 1;
	return 0;
}

typedef struct {
	int which;
	int pt;
} Indent;

static void pe_indent(ParaFmt *p, gconstpointer arg)
{
	const Indent *in = arg;
	if (in->which == 1)
		p->first = in->pt - p->left;
	else if (in->which == 2) {
		int abs_first = p->left + p->first;     /* the first line stays where it is */
		p->left = MAX(in->pt, 0);
		p->first = abs_first - p->left;
	} else
		p->right = MAX(in->pt, 0);
}

static gboolean ruler_press(GtkWidget *w, GdkEventButton *e, Rich *r)
{
	(void)w;
	if (e->button != 1)
		return FALSE;
	r->drag = ruler_hit(r, e->x, e->y);
	return r->drag != 0;
}

static gboolean ruler_motion(GtkWidget *w, GdkEventMotion *e, Rich *r)
{
	if (!r->drag)
		return FALSE;
	double x0, x1;
	ruler_geometry(r, &x0, &x1);
	/* to the nearest quarter of a centimetre (eighth of an inch) */
	double step = (metric() ? 72.0 / 2.54 : 72.0) / (metric() ? 4 : 8);
	double pt = r->drag == 3 ? (x1 - e->x) / r->ppp : (e->x - x0) / r->ppp;
	Indent in = {r->drag, (int)lround(round(pt / step) * step)};
	if (r->drag != 3)
		in.pt = CLAMP(in.pt, 0, (int)((x1 - x0) / r->ppp) - 36);
	else
		in.pt = CLAMP(in.pt, 0, (int)((x1 - x0) / r->ppp) - 72);
	edit_paras(r, pe_indent, &in);
	gtk_widget_queue_draw(w);
	return TRUE;
}

static gboolean ruler_release(GtkWidget *w, GdkEventButton *e, Rich *r)
{
	(void)w; (void)e;
	gboolean was = r->drag != 0;
	r->drag = 0;
	return was;
}

static void build_ruler(Rich *r)
{
	r->ruler = gtk_drawing_area_new();
	gtk_widget_set_size_request(r->ruler, -1, RULER_H);
	gtk_style_context_add_class(gtk_widget_get_style_context(r->ruler), "ruler");
	gtk_widget_add_events(r->ruler, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK);
	g_signal_connect(r->ruler, "draw", G_CALLBACK(ruler_draw), r);
	g_signal_connect(r->ruler, "button-press-event", G_CALLBACK(ruler_press), r);
	g_signal_connect(r->ruler, "motion-notify-event", G_CALLBACK(ruler_motion), r);
	g_signal_connect(r->ruler, "button-release-event", G_CALLBACK(ruler_release), r);
	/* the ruler follows the window's width */
	g_signal_connect_object(r->view, "size-allocate", G_CALLBACK(gtk_widget_queue_draw), r->ruler, G_CONNECT_SWAPPED);
	gtk_widget_show(r->ruler);
}

/* ---- A document's rich text ---- */

Rich *rich_new(GtkTextView *view, void (*changed)(gpointer), gpointer data)
{
	Rich *r = g_new0(Rich, 1);
	r->view = view;
	r->buf = gtk_text_view_get_buffer(view);
	r->ppp = pixels_per_point();
	r->tail = para_default;
	r->changed = changed;
	r->data = data;
	g_signal_connect_after(r->buf, "insert-text", G_CALLBACK(on_insert), r);
	g_signal_connect(r->buf, "delete-range", G_CALLBACK(on_delete_before), r);
	g_signal_connect_after(r->buf, "delete-range", G_CALLBACK(on_delete_after), r);
	g_signal_connect(r->buf, "apply-tag", G_CALLBACK(on_apply_tag), r);
	g_signal_connect(r->buf, "mark-set", G_CALLBACK(on_mark_set), r);
	PangoTabArray *tabs = pango_tab_array_new(1, TRUE);
	pango_tab_array_set_tab(tabs, 0, PANGO_TAB_LEFT, (int)lround(TAB_PT * r->ppp));
	gtk_text_view_set_tabs(view, tabs);
	pango_tab_array_free(tabs);
	build_bar(r);
	build_ruler(r);
	bar_update(r);
	return r;
}

/* The format bar, in a holder that asks for its natural width but none as its least: the window may
 * then be narrower than the whole bar (two windows side by side on a 1024-pixel screen, as g4-wm tiles
 * them), and the bar's end is cut off rather than the window held wide. */
GtkWidget *rich_bar(Rich *r)
{
	if (!r->holder) {
		GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
		gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
		gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(sw), TRUE);
		gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(sw), GTK_SHADOW_NONE);
		gtk_style_context_add_class(gtk_widget_get_style_context(sw), "bar-holder");
		GtkWidget *vp = gtk_viewport_new(NULL, NULL);
		gtk_viewport_set_shadow_type(GTK_VIEWPORT(vp), GTK_SHADOW_NONE);
		gtk_container_add(GTK_CONTAINER(vp), r->bar);
		gtk_container_add(GTK_CONTAINER(sw), vp);
		gtk_widget_show_all(sw);
		r->holder = sw;
	}
	return r->holder;
}
GtkWidget *rich_ruler(Rich *r) { return r->ruler; }

/* Done with: the window has gone (its bar and ruler with it), or with plain the document
 * goes plain, its formatting taken off and the bar and ruler with it. */
void rich_free(Rich *r, gboolean plain)
{
	if (!r)
		return;
	g_signal_handlers_disconnect_by_data(r->buf, r);
	if (r->list_id)
		g_source_remove(r->list_id);
	if (plain) {
		gtk_text_view_set_tabs(r->view, NULL);
		GtkTextIter s, e;
		gtk_text_buffer_get_bounds(r->buf, &s, &e);
		set_kind(r, &s, &e, NULL, NULL);
		gtk_widget_destroy(r->holder ? r->holder : r->bar);
		gtk_widget_destroy(r->ruler);
	}
	g_ptr_array_free(r->families, TRUE);
	g_free(r);
}

/* ==== RTF ==== */

/* ---- Reading ---- */

typedef struct {
	const char *family;
	gboolean bold, italic;
} Font;

typedef struct {
	int font;               /* \f: -1 none */
	gboolean b, i, u, s;
	double size;
	int fg, bg;             /* colour table entries; 0 the document's */
	ParaFmt p;
	int uc;                 /* characters standing in after \u */
	int dest;               /* 0 text, 1 skipped, 2 font table, 3 colour table */
} RState;

typedef struct {
	int start;              /* characters */
	CharFmt c;
} Run;

typedef struct {
	int start, end;
	ParaFmt p;
} Para;

typedef struct {
	GString *text;
	int chars;
	GArray *runs, *paras;
	int para_start;
	GHashTable *fonts;      /* int -> Font* */
	GPtrArray *colours;     /* "#rrggbb" (entry 0 "") */
	int deff;
	gunichar upper[128];    /* the code page's upper half */
	gboolean have_upper;
	const char *charset;
	int skip;               /* \u's stand-ins still to skip */
	gunichar high;          /* a surrogate waiting for its pair */
	int font_n;             /* the font table entry being read */
	GString *font_name;
	int red, green, blue;
} Rtf;

static const char *mono_family(const char *name)
{
	static const char *const mono[] = {"Menlo", "Monaco", "Courier", "Courier New", "Andale Mono", "SF Mono", "Consolas",
					   "Lucida Console", "PT Mono"};
	for (guint i = 0; i < G_N_ELEMENTS(mono); i++)
		if (!g_ascii_strcasecmp(name, mono[i]))
			return settings.mono_font;
	return NULL;
}

/* A Mac's font, as a family here: PostScript names (Helvetica-Bold) say the face too, and
 * the Mac's system faces are the desktop's own. */
static Font *font_from(const char *name)
{
	Font *f = g_new0(Font, 1);
	g_autofree char *n = g_strstrip(g_strdup(name));
	char *dash = strrchr(n, '-');
	if (dash) {
		const char *face = dash + 1;
		if (strstr(face, "Bold") || strstr(face, "Black") || strstr(face, "Heavy") || strstr(face, "Semibold"))
			f->bold = TRUE;
		if (strstr(face, "Italic") || strstr(face, "Oblique"))
			f->italic = TRUE;
		if (f->bold || f->italic || !strcmp(face, "Regular") || !strcmp(face, "Roman") || !strcmp(face, "Light") ||
		    !strcmp(face, "Medium"))
			*dash = 0;
	}
	static const char *const sans[] = {"Helvetica", "Helvetica Neue", "HelveticaNeue", "Arial", "Lucida Grande",
					   ".SFNSText", ".SFNS", "SF Pro", "SF Pro Text", ".AppleSystemUIFont", "Inter"};
	const char *mono = mono_family(n);
	if (mono)
		f->family = g_intern_string(mono);
	else {
		gboolean own = FALSE;
		for (guint i = 0; i < G_N_ELEMENTS(sans); i++)
			if (!g_ascii_strcasecmp(n, sans[i]))
				own = TRUE;
		if (!own && g_ascii_strcasecmp(n, desktop_family()))
			f->family = g_intern_string(n);
	}
	return f;
}

static void code_page(Rtf *t)
{
	if (t->have_upper)
		return;
	t->have_upper = TRUE;
	for (int b = 0x80; b <= 0xFF; b++) {
		char in = (char)b;
		g_autofree char *u = g_convert(&in, 1, "UTF-8", t->charset ? t->charset : "WINDOWS-1252", NULL, NULL, NULL);
		t->upper[b - 0x80] = u ? g_utf8_get_char(u) : 0xFFFD;
	}
}

static CharFmt char_of(Rtf *t, RState *s)
{
	CharFmt c;
	memset(&c, 0, sizeof c);
	Font *f = s->font >= 0 ? g_hash_table_lookup(t->fonts, GINT_TO_POINTER(s->font)) : NULL;
	if (f) {
		c.family = f->family;
		c.b = f->bold;
		c.i = f->italic;
	}
	c.b |= s->b;
	c.i |= s->i;
	c.u = s->u;
	c.s = s->s;
	c.size = fabs(s->size - BASE_SIZE) < 0.01 ? 0 : s->size;
	if (s->fg > 0 && s->fg < (int)t->colours->len)
		g_strlcpy(c.fg, t->colours->pdata[s->fg], sizeof c.fg);
	if (s->bg > 0 && s->bg < (int)t->colours->len)
		g_strlcpy(c.bg, t->colours->pdata[s->bg], sizeof c.bg);
	/* black words and white backgrounds are the document's own: they follow Dark */
	if (!strcmp(c.fg, "#000000"))
		c.fg[0] = 0;
	if (!strcmp(c.bg, "#ffffff"))
		c.bg[0] = 0;
	return c;
}

static gboolean same_char(const CharFmt *a, const CharFmt *b)
{
	return a->family == b->family && a->size == b->size && a->b == b->b && a->i == b->i && a->u == b->u &&
	       a->s == b->s && !strcmp(a->fg, b->fg) && !strcmp(a->bg, b->bg);
}

static void put(Rtf *t, RState *s, gunichar ch)
{
	if (s->dest == 1)
		return;
	if (s->dest == 2) {
		if (ch == ';') {
			g_hash_table_insert(t->fonts, GINT_TO_POINTER(t->font_n), font_from(t->font_name->str));
			g_string_truncate(t->font_name, 0);
		} else
			g_string_append_unichar(t->font_name, ch);
		return;
	}
	if (s->dest == 3) {
		if (ch == ';') {
			char hex[8];
			if (t->red < 0)
				hex[0] = 0;
			else
				g_snprintf(hex, sizeof hex, "#%02x%02x%02x", t->red & 255, t->green & 255, t->blue & 255);
			g_ptr_array_add(t->colours, g_strdup(hex));
			t->red = t->green = t->blue = -1;
		}
		return;
	}
	if (t->skip > 0) {
		t->skip--;
		return;
	}
	if (ch >= 0xD800 && ch <= 0xDBFF) {
		t->high = ch;
		return;
	}
	if (ch >= 0xDC00 && ch <= 0xDFFF) {
		if (!t->high)
			return;
		ch = 0x10000 + ((t->high - 0xD800) << 10) + (ch - 0xDC00);
		t->high = 0;
	}
	CharFmt c = char_of(t, s);
	Run *last = t->runs->len ? &g_array_index(t->runs, Run, t->runs->len - 1) : NULL;
	if (!last || !same_char(&last->c, &c)) {
		Run run = {t->chars, c};
		g_array_append_val(t->runs, run);
	}
	g_string_append_unichar(t->text, ch);
	t->chars++;
	if (ch == '\n') {
		Para p = {t->para_start, t->chars, s->p};
		g_array_append_val(t->paras, p);
		t->para_start = t->chars;
	}
}

static gboolean skipped_destination(const char *w)
{
	static const char *const d[] = {"info", "stylesheet", "pict", "object", "header", "footer", "headerl", "headerr",
					"footerl", "footerr", "listtable", "listoverridetable", "expandedcolortbl",
					"generator", "themedata", "colorschememapping", "latentstyles", "rsidtbl",
					"datastore", "xmlnstbl", "mmathPr", "fldinst", "bkmkstart", "bkmkend", "footnote",
					"annotation", "comment", "nonshppict", "shp", "revtbl", "filetbl", "pgdsctbl",
					"wgrffmtfilter", "panose", "falt", "fname", "themefont"};
	for (guint i = 0; i < G_N_ELEMENTS(d); i++)
		if (!strcmp(w, d[i]))
			return TRUE;
	return FALSE;
}

static void control(Rtf *t, RState *s, const char *w, gboolean has_n, int n)
{
	if (s->dest == 3) {
		if (!strcmp(w, "red")) t->red = n;
		else if (!strcmp(w, "green")) t->green = n;
		else if (!strcmp(w, "blue")) t->blue = n;
		return;
	}
	if (s->dest == 2) {
		if (!strcmp(w, "f") && has_n) {
			t->font_n = n;
			g_string_truncate(t->font_name, 0);
		} else if (skipped_destination(w))
			s->dest = 1;
		return;
	}
	if (!strcmp(w, "fonttbl")) {
		s->dest = 2;
		g_string_truncate(t->font_name, 0);
	} else if (!strcmp(w, "colortbl")) {
		s->dest = 3;
		t->red = t->green = t->blue = -1;
	} else if (skipped_destination(w))
		s->dest = 1;
	else if (s->dest == 1)
		return;
	else if (!strcmp(w, "mac") || (!strcmp(w, "ansicpg") && n == 10000)) {
		t->charset = "MACINTOSH";
		t->have_upper = FALSE;
	} else if (!strcmp(w, "ansicpg") && n > 0 && n != 1252) {
		static char cp[16];
		g_snprintf(cp, sizeof cp, "CP%d", n);
		t->charset = cp;
		t->have_upper = FALSE;
	} else if (!strcmp(w, "deff")) t->deff = n;
	else if (!strcmp(w, "par") || !strcmp(w, "line") || !strcmp(w, "sect") || !strcmp(w, "page")) put(t, s, '\n');
	else if (!strcmp(w, "tab")) put(t, s, '\t');
	else if (!strcmp(w, "bullet")) put(t, s, 0x2022);
	else if (!strcmp(w, "emdash")) put(t, s, 0x2014);
	else if (!strcmp(w, "endash")) put(t, s, 0x2013);
	else if (!strcmp(w, "lquote")) put(t, s, 0x2018);
	else if (!strcmp(w, "rquote")) put(t, s, 0x2019);
	else if (!strcmp(w, "ldblquote")) put(t, s, 0x201C);
	else if (!strcmp(w, "rdblquote")) put(t, s, 0x201D);
	else if (!strcmp(w, "u") && has_n) {
		put(t, s, (gunichar)(n < 0 ? n + 65536 : n));
		t->skip = s->uc;
	} else if (!strcmp(w, "uc")) s->uc = MAX(n, 0);
	else if (!strcmp(w, "plain")) {
		s->font = t->deff;
		s->b = s->i = s->u = s->s = FALSE;
		s->size = BASE_SIZE;
		s->fg = s->bg = 0;
	} else if (!strcmp(w, "b")) s->b = !has_n || n != 0;
	else if (!strcmp(w, "i")) s->i = !has_n || n != 0;
	else if (!strcmp(w, "ulnone")) s->u = FALSE;
	else if (g_str_has_prefix(w, "ul") && strcmp(w, "ulc")) s->u = !has_n || n != 0;
	else if (!strcmp(w, "strike") || !strcmp(w, "striked")) s->s = !has_n || n != 0;
	else if (!strcmp(w, "fs") && has_n) s->size = n / 2.0;
	else if (!strcmp(w, "f") && has_n) s->font = n;
	else if (!strcmp(w, "cf")) s->fg = n;
	else if (!strcmp(w, "cb") || !strcmp(w, "highlight")) s->bg = n;
	else if (!strcmp(w, "pard")) s->p = para_default;
	else if (!strcmp(w, "ql")) s->p.align = 0;
	else if (!strcmp(w, "qc")) s->p.align = 1;
	else if (!strcmp(w, "qr")) s->p.align = 2;
	else if (!strcmp(w, "qj")) s->p.align = 3;
	else if (!strcmp(w, "li")) s->p.left = n / 20;
	else if (!strcmp(w, "fi")) s->p.first = n / 20;
	else if (!strcmp(w, "ri")) s->p.right = n / 20;
	else if (!strcmp(w, "sl")) s->p.spacing = n > 0 ? n * 100 / 240 : 100;
	else if (!strcmp(w, "slmult") && n == 0) s->p.spacing = 100;
}

static void rtf_parse(Rtf *t, const char *p, const char *end)
{
	GArray *stack = g_array_new(FALSE, FALSE, sizeof(RState));
	RState s;
	memset(&s, 0, sizeof s);
	s.font = -1;
	s.size = BASE_SIZE;
	s.uc = 1;
	s.p = para_default;
	gboolean star = FALSE;
	while (p < end) {
		char ch = *p;
		if (ch == '{') {
			g_array_append_val(stack, s);
			p++;
		} else if (ch == '}') {
			if (s.dest == 2 && t->font_name->len)
				put(t, &s, ';');
			if (stack->len) {
				int dest = s.dest;
				ParaFmt para = s.p;
				s = g_array_index(stack, RState, stack->len - 1);
				g_array_set_size(stack, stack->len - 1);
				(void)dest;
				/* paragraph formatting set inside a group lasts to the paragraph's end, as Word and the Mac write it */
				if (s.dest == 0)
					s.p = para;
			}
			p++;
		} else if (ch == '\\') {
			p++;
			if (p >= end)
				break;
			if (g_ascii_isalpha(*p)) {
				char w[32];
				int k = 0;
				while (p < end && g_ascii_isalpha(*p)) {
					if (k < (int)sizeof w - 1)
						w[k++] = *p;
					p++;
				}
				w[k] = 0;
				gboolean has_n = FALSE, neg = FALSE;
				long n = 0;
				if (p < end && *p == '-') {
					neg = TRUE;
					p++;
				}
				while (p < end && g_ascii_isdigit(*p)) {
					has_n = TRUE;
					n = n * 10 + (*p - '0');
					if (n > 100000000)
						n = 100000000;
					p++;
				}
				if (neg)
					n = -n;
				if (p < end && *p == ' ')
					p++;
				if (star) {
					star = FALSE;
					if (strcmp(w, "fldinst") && !skipped_destination(w) && s.dest == 0) {
						s.dest = 1;
						continue;
					}
				}
				control(t, &s, w, has_n, (int)n);
			} else {
				char sym = *p++;
				if (sym == '\'') {
					if (p + 1 < end) {
						char hex[3] = {p[0], p[1], 0};
						int b = (int)strtol(hex, NULL, 16);
						p += 2;
						code_page(t);
						put(t, &s, b < 0x80 ? (gunichar)b : t->upper[b - 0x80]);
					}
				} else if (sym == '*')
					star = TRUE;
				else if (sym == '~')
					put(t, &s, 0xA0);
				else if (sym == '_')
					put(t, &s, 0x2011);
				else if (sym == '-')
					;
				else if (sym == '\n' || sym == '\r')
					put(t, &s, '\n');
				else
					put(t, &s, (gunichar)(guchar)sym);
			}
		} else if (ch == '\r' || ch == '\n') {
			p++;
		} else {
			/* plain text: a run of it at once */
			const char *q = p;
			while (q < end && *q != '{' && *q != '}' && *q != '\\' && *q != '\r' && *q != '\n')
				q++;
			for (; p < q; p++) {
				guchar b = (guchar)*p;
				if (b < 0x80)
					put(t, &s, b);
				else {
					code_page(t);
					put(t, &s, t->upper[b - 0x80]);
				}
			}
		}
	}
	if (t->para_start < t->chars) {
		Para last = {t->para_start, t->chars, s.p};
		g_array_append_val(t->paras, last);
	}
	g_array_free(stack, TRUE);
}

gboolean rich_is_rtf(const char *path, const char *head, gsize len)
{
	if (head && len >= 5 && !strncmp(head, "{\\rtf", 5))
		return TRUE;
	return path && g_str_has_suffix(path, ".rtf") && (!head || len == 0);
}

static void font_free(gpointer f) { g_free(f); }

/* A Mac's (and Word's) lists: "\t•\t" at the start, hung by the paragraph's indents: ours
 * are "•\t", hung by LIST_PT. (After the formatting is on: the words keep theirs.) */
static void tidy_lists(Rich *r)
{
	int lines = gtk_text_buffer_get_line_count(r->buf);
	for (int l = 0; l < lines; l++) {
		GtkTextIter lead, a, z;
		gtk_text_buffer_get_iter_at_line(r->buf, &lead, l);
		a = lead;
		if (gtk_text_iter_get_char(&a) == '\t')
			gtk_text_iter_forward_char(&a);
		if (!list_at(&a, NULL, NULL))
			continue;
		ParaFmt p;
		fmt_at(&lead, NULL, &p);
		if (!p.left && gtk_text_iter_equal(&lead, &a))
			continue;
		if (!gtk_text_iter_equal(&lead, &a))
			gtk_text_buffer_delete(r->buf, &lead, &a);
		gtk_text_buffer_get_iter_at_line(r->buf, &a, l);
		z = a;
		para_bounds(&a, &z);
		p.left = LIST_PT;
		p.first = -LIST_PT / 2;
		if (!gtk_text_iter_equal(&a, &z))
			apply_para(r, &a, &z, &p);
	}
}

gboolean rich_load(Rich *r, const char *data, gsize len, GError **error)
{
	Rtf t;
	memset(&t, 0, sizeof t);
	t.text = g_string_new(NULL);
	t.runs = g_array_new(FALSE, FALSE, sizeof(Run));
	t.paras = g_array_new(FALSE, FALSE, sizeof(Para));
	t.fonts = g_hash_table_new_full(NULL, NULL, NULL, font_free);
	t.colours = g_ptr_array_new_with_free_func(g_free);
	t.font_name = g_string_new(NULL);
	t.deff = 0;
	if (len < 5 || strncmp(data, "{\\rtf", 5)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "It isn't a rich text (RTF) document.");
		g_string_free(t.text, TRUE);
		g_array_free(t.runs, TRUE);
		g_array_free(t.paras, TRUE);
		g_hash_table_destroy(t.fonts);
		g_ptr_array_free(t.colours, TRUE);
		g_string_free(t.font_name, TRUE);
		return FALSE;
	}
	/* (the colour table's first entry, before its first ';', is the document's own: "") */
	rtf_parse(&t, data, data + len);

	r->loading++;
	gtk_text_buffer_set_text(r->buf, t.text->str, (int)t.text->len);
	GtkTextIter a, b;
	for (guint i = 0; i < t.runs->len; i++) {
		Run *run = &g_array_index(t.runs, Run, i);
		int end = i + 1 < t.runs->len ? g_array_index(t.runs, Run, i + 1).start : t.chars;
		CharFmt *c = &run->c;
		if (!c->family && !c->size && !c->b && !c->i && !c->u && !c->s && !*c->fg && !*c->bg)
			continue;
		gtk_text_buffer_get_iter_at_offset(r->buf, &a, run->start);
		gtk_text_buffer_get_iter_at_offset(r->buf, &b, end);
		apply_char(r, &a, &b, c);
	}
	for (guint i = 0; i < t.paras->len; i++) {
		Para *p = &g_array_index(t.paras, Para, i);
		if (!p->p.align && p->p.spacing == 100 && !p->p.left && !p->p.first && !p->p.right)
			continue;
		gtk_text_buffer_get_iter_at_offset(r->buf, &a, p->start);
		gtk_text_buffer_get_iter_at_offset(r->buf, &b, p->end);
		apply_para(r, &a, &b, &p->p);
	}
	tidy_lists(r);
	r->loading--;
	r->tail = t.paras->len ? g_array_index(t.paras, Para, t.paras->len - 1).p : para_default;

	g_string_free(t.text, TRUE);
	g_array_free(t.runs, TRUE);
	g_array_free(t.paras, TRUE);
	g_hash_table_destroy(t.fonts);
	g_ptr_array_free(t.colours, TRUE);
	g_string_free(t.font_name, TRUE);
	GtkTextIter start;
	gtk_text_buffer_get_start_iter(r->buf, &start);
	gtk_text_buffer_place_cursor(r->buf, &start);
	bar_update(r);
	return TRUE;
}

/* ---- Writing ---- */

static int index_of(GPtrArray *a, const char *s)
{
	for (guint i = 0; i < a->len; i++)
		if (!strcmp(a->pdata[i], s))
			return (int)i;
	g_ptr_array_add(a, (gpointer)s);
	return (int)a->len - 1;
}

static void put_rtf_text(GString *o, const char *s, const char *e)
{
	for (const char *p = s; p < e; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);
		if (c == '\\' || c == '{' || c == '}')
			g_string_append_printf(o, "\\%c", (char)c);
		else if (c == '\t')
			g_string_append(o, "\\tab ");
		else if (c == '\n')
			g_string_append(o, "\\\n");
		else if (c >= 0x20 && c < 0x80)
			g_string_append_c(o, (char)c);
		else if (c < 0x20)
			;
		else if (c < 0x10000)
			g_string_append_printf(o, "\\u%d ", c < 0x8000 ? (int)c : (int)c - 65536);
		else {
			gunichar v = c - 0x10000, hi = 0xD800 + (v >> 10), lo = 0xDC00 + (v & 0x3FF);
			g_string_append_printf(o, "\\u%d \\u%d ", (int)hi - 65536, (int)lo - 65536);
		}
	}
}

char *rich_save(Rich *r, gsize *len)
{
	const char *desk = desktop_family();
	GPtrArray *fonts = g_ptr_array_new(), *colours = g_ptr_array_new();
	g_ptr_array_add(fonts, (gpointer)desk);
	g_ptr_array_add(colours, (gpointer)"");

	/* a paragraph at a time: its formatting, then its runs, each written as what changed */
	GString *body = g_string_new(NULL);
	CharFmt cur;
	memset(&cur, 0, sizeof cur);
	int cur_font = 0, cur_fg = 0, cur_bg = 0;
	double cur_size = BASE_SIZE;
	int lines = gtk_text_buffer_get_line_count(r->buf);
	for (int l = 0; l < lines; l++) {
		GtkTextIter ls, le;
		gtk_text_buffer_get_iter_at_line(r->buf, &ls, l);
		if (gtk_text_iter_is_end(&ls) && l > 0)
			break;          /* the empty last paragraph: the \\ before it says it */
		le = ls;
		if (!gtk_text_iter_ends_line(&le))
			gtk_text_iter_forward_to_line_end(&le);
		ParaFmt p;
		fmt_at(&ls, NULL, &p);
		g_string_append(body, "\\pard");
		if (p.first < 0)
			g_string_append_printf(body, "\\tx%d", p.left * 20);
		for (int k = 1; k <= 12; k++)
			g_string_append_printf(body, "\\tx%d", (p.left + MIN(p.first, 0) + k * TAB_PT) * 20);
		if (p.left) g_string_append_printf(body, "\\li%d", p.left * 20);
		if (p.first) g_string_append_printf(body, "\\fi%d", p.first * 20);
		if (p.right) g_string_append_printf(body, "\\ri%d", p.right * 20);
		g_string_append(body, p.align == 1 ? "\\qc" : p.align == 2 ? "\\qr" : p.align == 3 ? "\\qj" : "\\ql");
		if (p.spacing != 100) g_string_append_printf(body, "\\sl%d\\slmult1", p.spacing * 240 / 100);
		g_string_append(body, "\\partightenfactor0\n");
		GtkTextIter a = ls;
		while (gtk_text_iter_compare(&a, &le) < 0) {
			GtkTextIter b = a;
			if (!gtk_text_iter_forward_to_tag_toggle(&b, NULL) || gtk_text_iter_compare(&b, &le) > 0 ||
			    gtk_text_iter_equal(&a, &b))
				b = le;
			CharFmt c;
			fmt_at(&a, &c, NULL);
			int font = index_of(fonts, c.family ? c.family : desk);
			int fg = *c.fg ? index_of(colours, g_intern_string(c.fg)) : 0;
			int bg = *c.bg ? index_of(colours, g_intern_string(c.bg)) : 0;
			double size = c.size > 0 ? c.size : BASE_SIZE;
			GString *d = g_string_new(NULL);
			if (font != cur_font) g_string_append_printf(d, "\\f%d", font);
			if (size != cur_size) g_string_append_printf(d, "\\fs%d", (int)lround(size * 2));
			if (c.b != cur.b) g_string_append(d, c.b ? "\\b" : "\\b0");
			if (c.i != cur.i) g_string_append(d, c.i ? "\\i" : "\\i0");
			if (c.u != cur.u) g_string_append(d, c.u ? "\\ul" : "\\ulnone");
			if (c.s != cur.s) g_string_append(d, c.s ? "\\strike" : "\\strike0");
			if (fg != cur_fg) g_string_append_printf(d, "\\cf%d", fg);
			if (bg != cur_bg) g_string_append_printf(d, "\\cb%d", bg);
			if (d->len) {
				g_string_append(body, d->str);
				g_string_append_c(body, ' ');
			}
			g_string_free(d, TRUE);
			cur = c;
			cur_font = font;
			cur_fg = fg;
			cur_bg = bg;
			cur_size = size;
			g_autofree char *text = gtk_text_iter_get_text(&a, &b);
			put_rtf_text(body, text, text + strlen(text));
			a = b;
		}
		if (!gtk_text_iter_is_end(&le))
			g_string_append(body, "\\\n");
	}

	GString *o = g_string_new("{\\rtf1\\ansi\\ansicpg1252\\uc0\\deff0\n{\\fonttbl");
	for (guint i = 0; i < fonts->len; i++) {
		const char *f = fonts->pdata[i];
		const char *kind = !g_ascii_strcasecmp(f, settings.mono_font) ? "fmodern" : "fnil";
		g_string_append_printf(o, "\\f%u\\%s\\fcharset0 ", i, kind);
		put_rtf_text(o, f, f + strlen(f));
		g_string_append_c(o, ';');
	}
	g_string_append(o, "}\n{\\colortbl;");
	for (guint i = 1; i < colours->len; i++) {
		unsigned rr = 0, gg = 0, bb = 0;
		sscanf((const char *)colours->pdata[i] + 1, "%02x%02x%02x", &rr, &gg, &bb);
		g_string_append_printf(o, "\\red%u\\green%u\\blue%u;", rr, gg, bb);
	}
	/* A4, as New Zealand's paper is; inches where they're used */
	g_string_append_printf(o, "}\n\\paperw%d\\paperh%d\\margl1440\\margr1440\\vieww12000\\viewh15840\\viewkind0\n",
			       metric() ? 11900 : 12240, metric() ? 16840 : 15840);
	g_string_append(o, "\\f0\\fs24 ");
	g_string_append(o, body->str);
	g_string_append(o, "}\n");
	g_string_free(body, TRUE);
	g_ptr_array_free(fonts, TRUE);
	g_ptr_array_free(colours, TRUE);
	if (len)
		*len = o->len;
	return g_string_free(o, FALSE);
}
