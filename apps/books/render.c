/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Laying a book out: each chapter (an XHTML file) read with libxml2's HTML parser into
 * blocks (paragraphs, headings, quotations, list items, pictures, rules), each block's
 * words set by Pango in the reader's type at the page's width, and the lines cut into
 * pages. One walk down a chapter's blocks does both jobs: finding where each page
 * starts, and drawing a page, so the two can never disagree.
 *
 * Typography is the reader's, not the book's style sheet (as Books' own fonts do):
 * justified text, paragraphs indented after the first, headings centred, no single
 * line left alone at the foot or head of a page. The book's own centring and its
 * italics, bold, small type and the like are kept.
 *
 * Only the chapter showing (and those either side) keep their Pango layouts; the rest
 * keep their text and where their pages start. Other chapters are laid out a step at
 * a time after the first page shows, so a book opens at once and the page count
 * follows. */
#include "books.h"
#include <libxml/HTMLparser.h>
#include <math.h>
#include <string.h>

enum { BK_TEXT, BK_IMAGE, BK_RULE };
enum { R_P, R_H1, R_H2, R_H3, R_H4, R_QUOTE, R_LI, R_PRE };
enum { A_LEFT, A_CENTER, A_RIGHT };

typedef struct {
	guint8 kind, role, align, level;
	gboolean indent;       /* a first-line indent: a paragraph straight after another */
	char *text;
	PangoAttrList *attrs;
	char *img;             /* a picture's name in the archive */
	PangoLayout *layout;   /* while its chapter is shown or being laid out */
	int gen;               /* the look and page it was laid out for */
} Block;

typedef struct {
	int block, line;
} PageStart;

typedef struct {
	GPtrArray *blocks;     /* Block*; NULL: not read yet */
	GHashTable *ids;       /* an element's id -> its block's index + 1 */
	GArray *pages;         /* PageStart: where each page found so far starts; NULL: not for this look */
	gboolean done;         /* every page found */
	int gen;
} Chapter;

struct Layouter {
	EBook *b;
	PangoContext *ctx;
	Look look;
	int w, h;
	int gen;
	Chapter *ch;
	int n;
	int keep, keep_page;   /* the page showing: only the blocks near it keep their layouts */
	GHashTable *pictures;  /* name -> GdkPixbuf, the few drawn last */
	gboolean rtl;          /* a right-to-left language (Hebrew, Arabic, Persian, Urdu) */
	int *toc_ch, *toc_block;   /* each contents entry's chapter, and block in it (-1: not found yet) */
	GQueue picture_order;
};

/* ---- Reading a chapter into blocks ---- */

typedef struct {
	Layouter *l;
	Chapter *c;
	const char *name;
	GString *text;
	PangoAttrList *attrs;
	int role, align, level;
	gboolean pre, space, after_break;   /* after a heading, rule, picture: no indent */
	gboolean list_ordered;
	int list_n;
} Builder;

static void flush(Builder *b)
{
	while (b->text->len && b->text->str[b->text->len - 1] == ' ')
		g_string_truncate(b->text, b->text->len - 1);
	if (!b->text->len) {
		pango_attr_list_unref(b->attrs);
		b->attrs = pango_attr_list_new();
		return;
	}
	Block *k = g_new0(Block, 1);
	k->kind = BK_TEXT;
	k->role = b->role;
	k->align = b->align;
	k->level = b->level;
	k->indent = b->role == R_P && !b->after_break && b->align == A_LEFT;
	k->text = g_string_free(b->text, FALSE);
	k->attrs = b->attrs;
	g_ptr_array_add(b->c->blocks, k);
	b->after_break = b->role >= R_H1 && b->role <= R_H4;
	b->text = g_string_new(NULL);
	b->attrs = pango_attr_list_new();
	b->space = FALSE;
}

static void add_block(Builder *b, int kind, const char *img)
{
	flush(b);
	Block *k = g_new0(Block, 1);
	k->kind = kind;
	k->img = g_strdup(img);
	k->align = A_CENTER;
	g_ptr_array_add(b->c->blocks, k);
	b->after_break = TRUE;
}

static void add_text(Builder *b, const char *t)
{
	for (const char *p = t; *p; p++) {
		if (!b->pre && (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r')) {
			if (!b->space && b->text->len)
				g_string_append_c(b->text, ' ');
			b->space = TRUE;
			continue;
		}
		if (b->pre && *p == '\n') {
			g_string_append(b->text, "\xe2\x80\xa8");   /* a line break that isn't a new paragraph */
			continue;
		}
		g_string_append_c(b->text, *p);
		b->space = FALSE;
	}
}

static gboolean has_class_or_style(xmlNodePtr n, const char *word)
{
	gboolean yes = FALSE;
	const char *names[] = {"class", "style", "align"};
	for (int i = 0; i < 3 && !yes; i++) {
		xmlChar *v = xmlGetProp(n, (const xmlChar *)names[i]);
		if (v) {
			char *low = g_ascii_strdown((char *)v, -1);
			yes = strstr(low, word) != NULL;
			g_free(low);
			xmlFree(v);
		}
	}
	return yes;
}

static gboolean tag_in(xmlNodePtr n, const char *const *tags)
{
	for (int i = 0; tags[i]; i++)
		if (!g_ascii_strcasecmp((const char *)n->name, tags[i]))
			return TRUE;
	return FALSE;
}

static void walk_nodes(Builder *b, xmlNodePtr n);

static void walk_node(Builder *b, xmlNodePtr n)
{
	if (n->type == XML_TEXT_NODE || n->type == XML_CDATA_SECTION_NODE) {
		if (n->content)
			add_text(b, (const char *)n->content);
		return;
	}
	if (n->type != XML_ELEMENT_NODE)
		return;
	const char *t = (const char *)n->name;
	static const char *const skip[] = {"head", "script", "style", "title", "nav", "noscript", NULL};
	if (tag_in(n, skip))
		return;
	/* An anchor (a contents entry's #fragment) leads to the block it's in */
	xmlChar *id = xmlGetProp(n, (const xmlChar *)"id");
	if (id) {
		g_hash_table_insert(b->c->ids, g_strdup((char *)id), GINT_TO_POINTER((int)b->c->blocks->len + 1));
		xmlFree(id);
	}
	if (!g_ascii_strcasecmp(t, "br")) {
		g_string_append(b->text, "\xe2\x80\xa8");
		b->space = TRUE;
		return;
	}
	if (!g_ascii_strcasecmp(t, "img") || !g_ascii_strcasecmp(t, "image")) {
		xmlChar *src = xmlGetProp(n, (const xmlChar *)"src");
		if (!src)
			src = xmlGetProp(n, (const xmlChar *)"href");   /* (SVG's <image xlink:href>) */
		if (src) {
			char *name = epub_resolve(b->name, (char *)src);
			if (name && g_hash_table_contains(b->l->b->pictures, name))
				add_block(b, BK_IMAGE, name);
			g_free(name);
			xmlFree(src);
		}
		return;
	}
	if (!g_ascii_strcasecmp(t, "hr")) {
		add_block(b, BK_RULE, NULL);
		return;
	}
	static const char *const headings[] = {"h1", "h2", "h3", "h4", "h5", "h6", NULL};
	static const char *const blocks[] = {"p", "div", "section", "article", "header", "footer", "figure", "figcaption", "aside",
					     "address", "center", "table", "tr", "dl", "dt", "dd", "body", "html", "main", NULL};
	if (tag_in(n, headings) || tag_in(n, blocks) || !g_ascii_strcasecmp(t, "blockquote") || !g_ascii_strcasecmp(t, "li") ||
	    !g_ascii_strcasecmp(t, "pre") || !g_ascii_strcasecmp(t, "ul") || !g_ascii_strcasecmp(t, "ol")) {
		flush(b);
		int role = b->role, align = b->align, level = b->level;
		gboolean pre = b->pre, ordered = b->list_ordered;
		int list_n = b->list_n;
		if (tag_in(n, headings)) {
			b->role = t[1] == '1' ? R_H1 : t[1] == '2' ? R_H2 : t[1] == '3' ? R_H3 : R_H4;
			b->align = A_CENTER;
		} else if (!g_ascii_strcasecmp(t, "blockquote")) {
			b->role = R_QUOTE;
			b->level++;
		} else if (!g_ascii_strcasecmp(t, "pre")) {
			b->role = R_PRE;
			b->pre = TRUE;
		} else if (!g_ascii_strcasecmp(t, "ul") || !g_ascii_strcasecmp(t, "ol")) {
			b->list_ordered = !g_ascii_strcasecmp(t, "ol");
			b->list_n = 0;
			b->level++;
		} else if (!g_ascii_strcasecmp(t, "li")) {
			b->role = R_LI;
			if (b->list_ordered)
				g_string_append_printf(b->text, "%d. ", ++b->list_n);
			else
				g_string_append(b->text, "\xe2\x80\xa2 ");
		} else if (b->role != R_QUOTE && b->role != R_LI)
			b->role = R_P;
		if (has_class_or_style(n, "center") || !g_ascii_strcasecmp(t, "center"))
			b->align = A_CENTER;
		else if (has_class_or_style(n, "right"))
			b->align = A_RIGHT;
		walk_nodes(b, n->children);
		flush(b);
		b->role = role;
		b->align = align;
		b->level = level;
		b->pre = pre;
		b->list_ordered = ordered;
		b->list_n = list_n;
		return;
	}
	/* Inline: its text, with what it makes it (italic, bold, small…) */
	guint start = b->text->len;
	walk_nodes(b, n->children);
	guint end = b->text->len;
	if (end <= start)
		return;
	PangoAttribute *a = NULL, *a2 = NULL;
	if (!g_ascii_strcasecmp(t, "em") || !g_ascii_strcasecmp(t, "i") || !g_ascii_strcasecmp(t, "cite") || !g_ascii_strcasecmp(t, "var") ||
	    !g_ascii_strcasecmp(t, "dfn"))
		a = pango_attr_style_new(PANGO_STYLE_ITALIC);
	else if (!g_ascii_strcasecmp(t, "strong") || !g_ascii_strcasecmp(t, "b"))
		a = pango_attr_weight_new(PANGO_WEIGHT_BOLD);
	else if (!g_ascii_strcasecmp(t, "code") || !g_ascii_strcasecmp(t, "tt") || !g_ascii_strcasecmp(t, "kbd") || !g_ascii_strcasecmp(t, "samp"))
		a = pango_attr_family_new("JetBrains Mono");
	else if (!g_ascii_strcasecmp(t, "small"))
		a = pango_attr_scale_new(0.85);
	else if (!g_ascii_strcasecmp(t, "sup") || !g_ascii_strcasecmp(t, "sub")) {
		a = pango_attr_scale_new(0.7);
		a2 = pango_attr_rise_new((t[1] == 'u' && t[2] == 'p' ? 1 : -1) * 4 * PANGO_SCALE);
	} else if (!g_ascii_strcasecmp(t, "span")) {
		if (has_class_or_style(n, "italic"))
			a = pango_attr_style_new(PANGO_STYLE_ITALIC);
		else if (has_class_or_style(n, "bold"))
			a = pango_attr_weight_new(PANGO_WEIGHT_BOLD);
		else if (has_class_or_style(n, "smcap") || has_class_or_style(n, "small-caps"))
			a = pango_attr_variant_new(PANGO_VARIANT_SMALL_CAPS);
	}
	if (a) {
		a->start_index = start;
		a->end_index = end;
		pango_attr_list_insert(b->attrs, a);
	}
	if (a2) {
		a2->start_index = start;
		a2->end_index = end;
		pango_attr_list_insert(b->attrs, a2);
	}
}

static void walk_nodes(Builder *b, xmlNodePtr n)
{
	for (; n; n = n->next)
		walk_node(b, n);
}

static void chapter_read(Layouter *l, int i)
{
	Chapter *c = &l->ch[i];
	if (c->blocks)
		return;
	c->blocks = g_ptr_array_new();
	c->ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	const char *name = l->b->spine->pdata[i];
	GBytes *data = epub_read(l->b, name);
	if (!data)
		return;
	gsize len;
	const char *d = g_bytes_get_data(data, &len);
	htmlDocPtr doc = htmlReadMemory(d, (int)len, NULL, "UTF-8",
					HTML_PARSE_RECOVER | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING | HTML_PARSE_NONET);
	if (doc) {
		Builder b = {0};
		b.l = l;
		b.c = c;
		b.name = name;
		b.text = g_string_new(NULL);
		b.attrs = pango_attr_list_new();
		b.after_break = TRUE;
		walk_nodes(&b, xmlDocGetRootElement(doc));
		flush(&b);
		g_string_free(b.text, TRUE);
		pango_attr_list_unref(b.attrs);
		xmlFreeDoc(doc);
	}
	g_bytes_unref(data);
	/* (The chapter's text lives in its blocks now: the file itself isn't kept.) */
	if (l->b->files)
		g_hash_table_remove(l->b->files, name);
}

/* ---- Setting the type ---- */

static double em(Layouter *l)
{
	return l->look.size;
}

static double role_scale(int role)
{
	switch (role) {
	case R_H1: return 1.6;
	case R_H2: return 1.35;
	case R_H3: return 1.15;
	case R_H4: return 1.0;
	case R_PRE: return 0.85;
	default: return 1.0;
	}
}

static int inset(Layouter *l, Block *k)
{
	if (k->role == R_QUOTE)
		return (int)(1.5 * em(l) * k->level);
	if (k->role == R_LI || k->level)
		return (int)(1.2 * em(l) * k->level);
	return 0;
}

static int margin_before(Layouter *l, Block *k)
{
	if (k->kind != BK_TEXT)
		return (int)(0.8 * em(l));
	switch (k->role) {
	case R_H1:
	case R_H2: return (int)(1.6 * em(l));
	case R_H3:
	case R_H4: return (int)(1.1 * em(l));
	case R_QUOTE:
	case R_PRE: return (int)(0.6 * em(l));
	case R_LI: return (int)(0.25 * em(l));
	default: return k->indent ? 0 : (int)(0.45 * em(l));   /* (unindented paragraphs: a little space) */
	}
}

static int margin_after(Layouter *l, Block *k)
{
	if (k->kind != BK_TEXT)
		return (int)(0.8 * em(l));
	switch (k->role) {
	case R_H1:
	case R_H2: return (int)(0.9 * em(l));
	case R_H3:
	case R_H4: return (int)(0.6 * em(l));
	case R_QUOTE:
	case R_PRE: return (int)(0.6 * em(l));
	default: return 0;
	}
}

static PangoLayout *layout_of(Layouter *l, Block *k)
{
	if (k->layout && k->gen == l->gen)
		return k->layout;
	g_clear_object(&k->layout);
	PangoLayout *pl = pango_layout_new(l->ctx);
	PangoFontDescription *fd = pango_font_description_from_string(k->role == R_PRE ? "JetBrains Mono" : l->look.font);
	pango_font_description_set_absolute_size(fd, l->look.size * role_scale(k->role) * PANGO_SCALE);
	if (k->role >= R_H1 && k->role <= R_H4)
		pango_font_description_set_weight(fd, PANGO_WEIGHT_SEMIBOLD);
	pango_layout_set_font_description(pl, fd);
	pango_font_description_free(fd);
	int in = inset(l, k);
	pango_layout_set_width(pl, MAX(40, l->w - in - (k->role == R_QUOTE ? in : 0)) * PANGO_SCALE);
	pango_layout_set_wrap(pl, PANGO_WRAP_WORD_CHAR);
	pango_layout_set_alignment(pl, k->align == A_CENTER ? PANGO_ALIGN_CENTER : k->align == A_RIGHT ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
	/* (Not a block with line breaks in it: Pango would stretch each line that ends at one.) */
	pango_layout_set_justify(pl, l->look.justify && k->align == A_LEFT && (k->role == R_P || k->role == R_QUOTE || k->role == R_LI) &&
				 !strstr(k->text, "\xe2\x80\xa8"));
	if (k->indent)
		pango_layout_set_indent(pl, (int)(1.4 * em(l) * PANGO_SCALE));
	pango_layout_set_line_spacing(pl, k->role >= R_H1 && k->role <= R_H4 ? 1.1f : 1.32f);
	/* The book's own direction (its language), not each paragraph's first letter's: a
	 * line of English that begins with a Hebrew word stays left to right. */
	if (!l->rtl)
		pango_layout_set_auto_dir(pl, FALSE);
	pango_layout_set_text(pl, k->text, -1);
	pango_layout_set_attributes(pl, k->attrs);
	k->layout = pl;
	k->gen = l->gen;
	return pl;
}

/* A picture's size on the page: its own, made smaller to fit the page if need be. */
static void picture_box(Layouter *l, Block *k, int *w, int *h)
{
	guint packed = GPOINTER_TO_UINT(g_hash_table_lookup(l->b->pictures, k->img));
	int pw = (int)(packed >> 16), ph = (int)(packed & 0xffff);
	if (pw <= 0 || ph <= 0) {
		*w = *h = 0;
		return;
	}
	double s = MIN(1.0, MIN((double)l->w / pw, (double)l->h * 0.92 / ph));
	*w = MAX(1, (int)(pw * s));
	*h = MAX(1, (int)(ph * s));
}

static GdkPixbuf *picture(Layouter *l, Block *k, int w, int h)
{
	char *key = g_strdup_printf("%s@%dx%d", k->img, w, h);
	GdkPixbuf *pb = g_hash_table_lookup(l->pictures, key);
	if (pb) {
		g_free(key);
		return pb;
	}
	GBytes *data = epub_read(l->b, k->img);
	if (data) {
		GdkPixbufLoader *ld = gdk_pixbuf_loader_new();
		gdk_pixbuf_loader_set_size(ld, w, h);
		gsize n;
		const guchar *d = g_bytes_get_data(data, &n);
		if (gdk_pixbuf_loader_write(ld, d, n, NULL) && gdk_pixbuf_loader_close(ld, NULL) && gdk_pixbuf_loader_get_pixbuf(ld))
			pb = g_object_ref(gdk_pixbuf_loader_get_pixbuf(ld));
		else
			gdk_pixbuf_loader_close(ld, NULL);
		g_object_unref(ld);
		g_bytes_unref(data);
	}
	if (!pb) {
		g_free(key);
		return NULL;
	}
	g_hash_table_insert(l->pictures, key, pb);
	g_queue_push_tail(&l->picture_order, key);
	while (g_queue_get_length(&l->picture_order) > 6) {   /* the last few only */
		char *old = g_queue_pop_head(&l->picture_order);
		g_hash_table_remove(l->pictures, old);
	}
	return pb;
}

/* ---- Pages ---- */

/* From start, the blocks onto one page (drawn at x, y if cr is given). The next page's
 * start is returned (block == the chapter's count: the chapter is over). */
static PageStart walk(Layouter *l, Chapter *c, PageStart s, cairo_t *cr, double x0, double y0, const double fg[3])
{
	int n = (int)c->blocks->len;
	double y = 0;
	int prev_after = 0;
	gboolean top = TRUE;
	for (int bi = s.block; bi < n; bi++) {
		Block *k = c->blocks->pdata[bi];
		int before = top ? 0 : MAX(prev_after, margin_before(l, k));
		if (k->kind != BK_TEXT) {
			int w = l->w, h = 1;
			if (k->kind == BK_IMAGE)
				picture_box(l, k, &w, &h);
			if (k->kind == BK_RULE)
				w = l->w / 4;
			if (!top && y + before + h > l->h)
				return (PageStart){bi, 0};
			y += before;
			if (cr && k->kind == BK_IMAGE && w > 1) {
				GdkPixbuf *pb = picture(l, k, w, h);
				if (pb) {
					gdk_cairo_set_source_pixbuf(cr, pb, x0 + (l->w - w) / 2.0, y0 + y);
					cairo_paint(cr);
				}
			} else if (cr && k->kind == BK_RULE) {
				cairo_set_source_rgba(cr, fg[0], fg[1], fg[2], .35);
				cairo_rectangle(cr, x0 + (l->w - w) / 2.0, y0 + y, w, 1);
				cairo_fill(cr);
			}
			y += h;
			top = FALSE;
			prev_after = margin_after(l, k);
			continue;
		}
		PangoLayout *pl = layout_of(l, k);
		int count = pango_layout_get_line_count(pl), first = bi == s.block ? s.line : 0, in = inset(l, k);
		PangoLayoutIter *it = pango_layout_get_iter(pl);
		int li = 0;
		gboolean any = FALSE;
		do {
			if (li < first) {
				li++;
				continue;
			}
			PangoRectangle log;
			pango_layout_iter_get_line_extents(it, NULL, &log);
			double lh = log.height / (double)PANGO_SCALE, gap = any ? 0 : before;
			gboolean fits = y + gap + lh <= l->h, next_fits = y + gap + 2 * lh <= l->h;
			if (!top) {
				if (!fits)
					break;
				/* No paragraph's first line alone at the foot of a page, */
				if (!any && li == 0 && count > 1 && !next_fits)
					break;
				/* nor its last line alone at the head of the next. */
				if (any && li == count - 2 && li - first >= 2 && !next_fits)
					break;
			}
			y += gap;
			if (cr) {
				int base = pango_layout_iter_get_baseline(it);
				cairo_set_source_rgb(cr, fg[0], fg[1], fg[2]);
				cairo_move_to(cr, x0 + in + log.x / (double)PANGO_SCALE, y0 + y + (base - log.y) / (double)PANGO_SCALE);
				pango_cairo_show_layout_line(cr, pango_layout_iter_get_line_readonly(it));
			}
			y += lh;
			top = FALSE;
			any = TRUE;
			li++;
		} while (pango_layout_iter_next_line(it));
		pango_layout_iter_free(it);
		if (li < count)
			return (PageStart){bi, li};
		prev_after = margin_after(l, k);
	}
	return (PageStart){n, 0};
}

static void drop_layouts(Chapter *c)
{
	for (guint i = 0; c->blocks && i < c->blocks->len; i++)
		g_clear_object(&((Block *)c->blocks->pdata[i])->layout);
}

/* Only the blocks of the pages near the one showing keep their layouts (a long chapter's
 * thousand paragraphs would otherwise keep theirs all). */
static void trim_layouts(Layouter *l, Chapter *c, int page)
{
	if (!c->pages || !c->blocks)
		return;
	int n = (int)c->blocks->len, pages = (int)c->pages->len;
	int lo = g_array_index(c->pages, PageStart, CLAMP(page - 2, 0, pages - 1)).block;
	int hi = page + 3 < pages ? g_array_index(c->pages, PageStart, page + 3).block : n;
	for (int i = 0; i < n; i++)
		if (i < lo || i > hi)
			g_clear_object(&((Block *)c->blocks->pdata[i])->layout);
	(void)l;
}

static void chapter_reset(Layouter *l, int i)
{
	Chapter *c = &l->ch[i];
	if (c->pages && c->gen == l->gen)
		return;
	chapter_read(l, i);
	if (c->pages)
		g_array_unref(c->pages);
	c->pages = g_array_new(FALSE, FALSE, sizeof(PageStart));
	PageStart z = {0, 0};
	g_array_append_val(c->pages, z);
	c->gen = l->gen;
	c->done = c->blocks->len == 0;
}

/* One more page of a chapter found. FALSE: there are no more. */
static gboolean chapter_more(Layouter *l, Chapter *c)
{
	if (c->done)
		return FALSE;
	PageStart s = g_array_index(c->pages, PageStart, c->pages->len - 1);
	PageStart next = walk(l, c, s, NULL, 0, 0, NULL);
	if (next.block == s.block && next.line == s.line)   /* (never: a page always takes something) */
		next = (PageStart){s.block + 1, 0};
	if (next.block >= (int)c->blocks->len) {
		c->done = TRUE;
		return FALSE;
	}
	g_array_append_val(c->pages, next);
	return TRUE;
}

/* A chapter laid out as far as page want (-1: all of it). */
static void chapter_lay_to(Layouter *l, int i, int want)
{
	chapter_reset(l, i);
	Chapter *c = &l->ch[i];
	while (!c->done && (want < 0 || (int)c->pages->len <= want + 1))
		chapter_more(l, c);
	if (i == l->keep)
		trim_layouts(l, c, l->keep_page);
	else
		drop_layouts(c);
}

static void chapter_lay(Layouter *l, int i)
{
	chapter_lay_to(l, i, -1);
}

/* ---- The public side ---- */

Layouter *lay_new(EBook *b, PangoContext *ctx)
{
	Layouter *l = g_new0(Layouter, 1);
	l->b = b;
	l->ctx = g_object_ref(ctx);
	l->n = (int)b->spine->len;
	l->ch = g_new0(Chapter, MAX(l->n, 1));
	l->look.font = g_strdup("P052");
	l->look.size = 18;
	l->look.justify = TRUE;
	l->w = 500;
	l->h = 640;
	l->gen = 1;
	l->pictures = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
	static const char *const rtl[] = {"he", "ar", "fa", "ur", "yi", NULL};
	for (int i = 0; b->language && rtl[i]; i++)
		l->rtl |= g_str_has_prefix(b->language, rtl[i]);
	g_queue_init(&l->picture_order);
	l->toc_ch = g_new(int, b->toc->len + 1);
	l->toc_block = g_new(int, b->toc->len + 1);
	for (guint i = 0; i < b->toc->len; i++) {
		l->toc_ch[i] = lay_chapter_of(l, ((TocEntry *)b->toc->pdata[i])->href, NULL);
		l->toc_block[i] = -1;
	}
	return l;
}

void lay_free(Layouter *l)
{
	if (!l)
		return;
	g_free(l->toc_ch);
	g_free(l->toc_block);
	for (int i = 0; i < l->n; i++) {
		Chapter *c = &l->ch[i];
		for (guint j = 0; c->blocks && j < c->blocks->len; j++) {
			Block *k = c->blocks->pdata[j];
			g_clear_object(&k->layout);
			g_free(k->text);
			g_free(k->img);
			if (k->attrs)
				pango_attr_list_unref(k->attrs);
			g_free(k);
		}
		if (c->blocks)
			g_ptr_array_unref(c->blocks);
		if (c->ids)
			g_hash_table_unref(c->ids);
		if (c->pages)
			g_array_unref(c->pages);
	}
	g_free(l->ch);
	g_hash_table_unref(l->pictures);
	g_queue_clear(&l->picture_order);   /* (its keys were the table's) */
	g_free(l->look.font);
	g_object_unref(l->ctx);
	g_free(l);
}

void lay_set_look(Layouter *l, const Look *look)
{
	g_free(l->look.font);
	l->look = *look;
	l->look.font = g_strdup(look->font);
	l->gen++;
}

/* The page's colours only: nothing laid out again. */
void lay_set_theme(Layouter *l, int theme)
{
	l->look.theme = theme;
}

void lay_set_page(Layouter *l, int width, int height)
{
	if (width == l->w && height == l->h)
		return;
	l->w = MAX(120, width);
	l->h = MAX(120, height);
	l->gen++;
	g_hash_table_remove_all(l->pictures);    /* (made again at the new size) */
	g_queue_clear(&l->picture_order);
}

int lay_pages(Layouter *l, int chapter)
{
	if (chapter < 0 || chapter >= l->n)
		return 0;
	chapter_lay(l, chapter);
	return (int)l->ch[chapter].pages->len;
}

/* Is there a page here (the chapter laid out as far as it, and no further)? */
gboolean lay_has_page(Layouter *l, int chapter, int page)
{
	if (chapter < 0 || chapter >= l->n || page < 0)
		return FALSE;
	chapter_lay_to(l, chapter, page);
	return page < (int)l->ch[chapter].pages->len;
}

gboolean lay_chapter_done(Layouter *l, int chapter)
{
	return chapter >= 0 && chapter < l->n && l->ch[chapter].pages && l->ch[chapter].gen == l->gen && l->ch[chapter].done;
}

/* One more page of the book laid out (of the first chapter not done yet): small steps,
 * so laying out the rest of a book never holds up a page being turned. FALSE: all done. */
gboolean lay_step(Layouter *l)
{
	for (int i = 0; i < l->n; i++)
		if (!lay_chapter_done(l, i)) {
			chapter_reset(l, i);
			chapter_more(l, &l->ch[i]);
			if (l->ch[i].done && i != l->keep)
				drop_layouts(&l->ch[i]);
			return TRUE;
		}
	return FALSE;
}

int lay_first_page(Layouter *l, int chapter)
{
	int p = 0;
	for (int i = 0; i < chapter && i < l->n; i++) {
		if (!lay_chapter_done(l, i))
			return -1;
		p += (int)l->ch[i].pages->len;
	}
	return p;
}

int lay_total_pages(Layouter *l)
{
	return lay_first_page(l, l->n);
}

static int line_of(Layouter *l, Block *k, int offset)
{
	if (k->kind != BK_TEXT)
		return 0;
	int line = 0;
	pango_layout_index_to_line_x(layout_of(l, k), CLAMP(offset, 0, (int)strlen(k->text)), FALSE, &line, NULL);
	return line;
}

int lay_page_of(Layouter *l, Place p)
{
	if (p.chapter < 0 || p.chapter >= l->n)
		return 0;
	chapter_reset(l, p.chapter);
	Chapter *c = &l->ch[p.chapter];
	if (!c->blocks->len)
		return 0;
	int block = CLAMP(p.block, 0, (int)c->blocks->len - 1);
	int line = line_of(l, c->blocks->pdata[block], p.offset);
	/* As far as the page after it (or the chapter's end) */
	for (;;) {
		PageStart *last = &g_array_index(c->pages, PageStart, c->pages->len - 1);
		if (last->block > block || (last->block == block && last->line > line) || !chapter_more(l, c))
			break;
	}
	int page = 0;
	for (guint i = 0; i < c->pages->len; i++) {
		PageStart *s = &g_array_index(c->pages, PageStart, i);
		if (s->block < block || (s->block == block && s->line <= line))
			page = (int)i;
		else
			break;
	}
	return page;
}

Place lay_page_place(Layouter *l, int chapter, int page)
{
	Place p = {CLAMP(chapter, 0, MAX(0, l->n - 1)), 0, 0};
	if (l->n <= 0)
		return p;
	chapter_lay_to(l, p.chapter, page);
	Chapter *c = &l->ch[p.chapter];
	if (!c->pages->len)
		return p;
	PageStart *s = &g_array_index(c->pages, PageStart, CLAMP(page, 0, (int)c->pages->len - 1));
	p.block = s->block;
	if (s->block < (int)c->blocks->len) {
		Block *k = c->blocks->pdata[s->block];
		if (k->kind == BK_TEXT && s->line > 0) {
			PangoLayoutLine *ln = pango_layout_get_line_readonly(layout_of(l, k), s->line);
			p.offset = ln ? ln->start_index : 0;
		}
	}
	return p;
}

void lay_theme_colours(int theme, double bg[3], double fg[3])
{
	static const double t[N_THEMES][6] = {
		{1, 1, 1, .11, .11, .12},               /* White */
		{.976, .945, .882, .36, .27, .2},       /* Sepia */
		{.36, .36, .37, .9, .9, .9},            /* Gray */
		{.07, .07, .075, .7, .7, .7},           /* Night */
	};
	int i = CLAMP(theme, 0, N_THEMES - 1);
	for (int k = 0; k < 3; k++) {
		bg[k] = t[i][k];
		fg[k] = t[i][k + 3];
	}
}

void lay_draw_page(Layouter *l, cairo_t *cr, int chapter, int page, double x, double y)
{
	if (chapter < 0 || chapter >= l->n)
		return;
	/* Only the page showing (and those near it) keep their layouts. */
	if (chapter != l->keep && l->keep >= 0 && l->keep < l->n)
		drop_layouts(&l->ch[l->keep]);
	l->keep = chapter;
	l->keep_page = page;
	chapter_lay_to(l, chapter, page);
	Chapter *c = &l->ch[chapter];
	if (page < 0 || page >= (int)c->pages->len)
		return;
	double bg[3], fg[3];
	lay_theme_colours(l->look.theme, bg, fg);
	walk(l, c, g_array_index(c->pages, PageStart, page), cr, x, y, fg);
	trim_layouts(l, c, page);
}

int lay_chapter_of(Layouter *l, const char *href, int *block)
{
	if (block)
		*block = 0;
	if (!href)
		return -1;
	const char *hash = strchr(href, '#');
	char *file = hash ? g_strndup(href, hash - href) : g_strdup(href);
	int found = -1;
	for (int i = 0; i < l->n && found < 0; i++)
		if (!strcmp(l->b->spine->pdata[i], file))
			found = i;
	g_free(file);
	if (found >= 0 && hash && hash[1] && block) {
		chapter_read(l, found);
		int b = GPOINTER_TO_INT(g_hash_table_lookup(l->ch[found].ids, hash + 1));
		*block = b > 0 ? MIN(b - 1, (int)MAX(1, l->ch[found].blocks->len) - 1) : 0;
	}
	return found;
}

/* The name at the top of a page: the last entry of the contents at or before it. */
const char *lay_section_title(Layouter *l, Place p)
{
	const char *best = NULL;
	int bc = -1, bb = -1;
	for (guint i = 0; i < l->b->toc->len; i++) {
		int c = l->toc_ch[i];
		if (c < 0 || c > p.chapter || c < bc)
			continue;
		int b = 0;
		if (c == p.chapter) {
			if (l->toc_block[i] < 0) {   /* (where in its chapter: found once) */
				lay_chapter_of(l, ((TocEntry *)l->b->toc->pdata[i])->href, &b);
				l->toc_block[i] = b;
			}
			b = l->toc_block[i];
			if (b > p.block)
				continue;
		}
		if (c > bc || b >= bb) {
			bc = c;
			bb = b;
			best = ((TocEntry *)l->b->toc->pdata[i])->title;
		}
	}
	return best && *best ? best : l->b->title;
}

double lay_progress(Layouter *l, Place p)
{
	if (!l->b->total || p.chapter < 0)
		return 0;
	gsize before = 0;
	for (int i = 0; i < p.chapter && i < (int)l->b->sizes->len; i++)
		before += g_array_index(l->b->sizes, gsize, i);
	double in = 0;
	Chapter *c = p.chapter < l->n ? &l->ch[p.chapter] : NULL;
	if (c && c->blocks && c->blocks->len)
		in = (double)p.block / c->blocks->len;
	gsize here = p.chapter < (int)l->b->sizes->len ? g_array_index(l->b->sizes, gsize, p.chapter) : 0;
	return CLAMP((before + in * here) / (double)l->b->total, 0, 1);
}
