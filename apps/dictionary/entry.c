/* SPDX-License-Identifier: GPL-2.0-or-later */
/* An entry, set in a text view as the Mac's Dictionary sets it: the headword large with
 * its pronunciation, each part of speech, the meanings numbered with their examples in
 * italics; the thesaurus's words for each meaning, the opposites under them. Every word
 * of the thesaurus (and a form's root) is a link: clicked, it's looked up. */
#include "dictionary.h"
#include <string.h>

static GtkTextTag *tag(GtkTextBuffer *b, const char *name)
{
	return gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(b), name);
}

/* The theme's own colours (light or dark), for the quieter text and the links. */
static void colour_tags(GtkTextView *v)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer(v);
	GtkStyleContext *sc = gtk_widget_get_style_context(GTK_WIDGET(v));
	GdkRGBA quiet, link;
	if (!gtk_style_context_lookup_color(sc, "g4_text_secondary", &quiet)) {
		gtk_style_context_get_color(sc, GTK_STATE_FLAG_NORMAL, &quiet);
		quiet.alpha = .6;
	}
	if (!gtk_style_context_lookup_color(sc, "g4_link", &link) && !gtk_style_context_lookup_color(sc, "link_color", &link))
		gdk_rgba_parse(&link, "#0a6ed1");
	const char *q[] = {"pron", "ex", "label", "note", "section", "gloss"};
	for (guint i = 0; i < G_N_ELEMENTS(q); i++)
		if (tag(b, q[i]))
			g_object_set(tag(b, q[i]), "foreground-rgba", &quiet, NULL);
	if (tag(b, "link"))
		g_object_set(tag(b, "link"), "foreground-rgba", &link, NULL);
}

static void make_tags(GtkTextView *v, int size)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer(v);
	if (!tag(b, "body")) {
		gtk_text_buffer_create_tag(b, "body", "pixels-below-lines", 3, "wrap-mode", GTK_WRAP_WORD, NULL);
		gtk_text_buffer_create_tag(b, "head", "weight", 600, "pixels-below-lines", 6, NULL);
		gtk_text_buffer_create_tag(b, "pron", NULL);
		gtk_text_buffer_create_tag(b, "pos", "pixels-above-lines", 14, "pixels-below-lines", 6, NULL);
		gtk_text_buffer_create_tag(b, "sense", "left-margin", 46, "indent", -20, "pixels-below-lines", 8, NULL);
		gtk_text_buffer_create_tag(b, "num", "weight", 700, NULL);
		gtk_text_buffer_create_tag(b, "ex", "style", PANGO_STYLE_ITALIC, NULL);
		gtk_text_buffer_create_tag(b, "gloss", NULL);
		gtk_text_buffer_create_tag(b, "label", "weight", 700, NULL);
		gtk_text_buffer_create_tag(b, "note", "style", PANGO_STYLE_ITALIC, "pixels-below-lines", 8, NULL);
		gtk_text_buffer_create_tag(b, "section", "weight", 700, "pixels-above-lines", 20, "pixels-below-lines", 6, NULL);
		gtk_text_buffer_create_tag(b, "first", "weight", 600, NULL);
		gtk_text_buffer_create_tag(b, "link", NULL);
		/* (a line under a numbered one, or a meaning with no number: in line with the text) */
		gtk_text_buffer_create_tag(b, "para", "left-margin", 46, "indent", 0, "pixels-below-lines", 8, NULL);
		g_signal_connect(v, "style-updated", G_CALLBACK(colour_tags), NULL);
	}
	g_object_set(tag(b, "body"), "size-points", (double)size, NULL);
	g_object_set(tag(b, "head"), "size-points", size * 1.7, NULL);
	g_object_set(tag(b, "pron"), "size-points", size * 1.2, NULL);
	g_object_set(tag(b, "pos"), "size-points", size * 1.2, NULL);
	g_object_set(tag(b, "gloss"), "size-points", size * .9, NULL);
	g_object_set(tag(b, "label"), "size-points", size * .72, NULL);
	g_object_set(tag(b, "section"), "size-points", size * .78, NULL);
	colour_tags(v);
}

static void put(GtkTextBuffer *b, const char *text, const char *t1, const char *t2)
{
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(b, &end);
	gtk_text_buffer_insert_with_tags_by_name(b, &end, text, -1, "body", t1, t2, NULL);
}

static void put_links(GtkTextBuffer *b, GPtrArray *words, int from, const char *outer, gboolean bold_first)
{
	for (guint i = 0; i < words->len; i++) {
		if (i || from)
			put(b, ", ", outer, NULL);
		GtkTextIter s, e;
		gtk_text_buffer_get_end_iter(b, &s);
		int at = gtk_text_iter_get_offset(&s);
		put(b, words->pdata[i], outer, "link");
		if (bold_first && !i && !from) {
			gtk_text_buffer_get_iter_at_offset(b, &s, at);
			gtk_text_buffer_get_end_iter(b, &e);
			gtk_text_buffer_apply_tag_by_name(b, "first", &s, &e);
		}
	}
}

static void head(GtkTextBuffer *b, WnEntry *e)
{
	if (e->asked) {
		char *n = g_strdup_printf("\xe2\x80\x9c%s\xe2\x80\x9d is a form of ", e->asked);
		put(b, n, "note", NULL);
		g_free(n);
		put(b, e->word, "note", "link");
		put(b, ".\n", "note", NULL);
	}
	put(b, e->word, "head", NULL);
	if (e->pron) {
		char *p = g_strdup_printf("   | %s |", e->pron);
		put(b, p, "pron", NULL);
		g_free(p);
	}
	put(b, "\n", NULL, NULL);
}

static void dictionary(GtkTextBuffer *b, WnEntry *e, int most)
{
	for (guint i = 0; i < e->parts->len; i++) {
		WnPart *p = e->parts->pdata[i];
		put(b, wn_pos_name(p->pos), "pos", NULL);
		put(b, "\n", "pos", NULL);
		guint n = most ? MIN((guint)most, p->senses->len) : p->senses->len;
		for (guint j = 0; j < n; j++) {
			WnSense *s = p->senses->pdata[j];
			char num[16];
			snprintf(num, sizeof num, "%u  ", j + 1);
			const char *box = n > 1 ? "sense" : "para";
			if (n > 1)
				put(b, num, box, "num");
			put(b, s->def, box, NULL);
			for (guint k = 0; k < s->examples->len && k < 2; k++) {
				put(b, k ? " | " : ": ", box, NULL);
				put(b, s->examples->pdata[k], box, "ex");
			}
			put(b, "\n", box, NULL);
		}
		if (most && p->senses->len > n) {
			char *more = g_strdup_printf("%u more meanings\n", p->senses->len - n);
			put(b, more, "para", "ex");
			g_free(more);
		}
	}
	if (e->forms->len) {
		put(b, "\n", NULL, NULL);
		put(b, "Also a form of ", "note", NULL);
		for (guint i = 0; i < e->forms->len; i++) {
			char *f = e->forms->pdata[i], *paren = strstr(f, " (");
			char *w = paren ? g_strndup(f, (gsize)(paren - f)) : g_strdup(f);
			if (i)
				put(b, i + 1 == e->forms->len ? " and " : ", ", "note", NULL);
			put(b, w, "note", "link");
			if (paren)
				put(b, paren, "note", NULL);
			g_free(w);
		}
		put(b, ".\n", "note", NULL);
	}
}

static gboolean thesaurus(GtkTextBuffer *b, WnEntry *e, int most)
{
	gboolean any = FALSE;
	for (guint i = 0; i < e->parts->len; i++) {
		WnPart *p = e->parts->pdata[i];
		gboolean said = FALSE;
		int n = 0;
		for (guint j = 0; j < p->senses->len && (!most || n < most); j++) {
			WnSense *s = p->senses->pdata[j];
			if (!s->synonyms->len && !s->similar->len && !s->antonyms->len)
				continue;
			if (!said) {
				put(b, wn_pos_name(p->pos), "pos", NULL);
				put(b, "\n", "pos", NULL);
				said = TRUE;
			}
			char num[16];
			snprintf(num, sizeof num, "%d  ", ++n);
			put(b, num, "sense", "num");
			put_links(b, s->synonyms, 0, "sense", TRUE);
			put_links(b, s->similar, (int)s->synonyms->len, "sense", !s->synonyms->len);
			if (!s->synonyms->len && !s->similar->len)
				put(b, "\xe2\x80\x94", "sense", NULL);
			put(b, "\n", "sense", NULL);
			put(b, s->def, "para", "gloss");
			put(b, "\n", "para", "gloss");
			if (s->antonyms->len) {
				put(b, "OPPOSITES   ", "para", "label");
				put_links(b, s->antonyms, 0, "para", FALSE);
				put(b, "\n", "para", NULL);
			}
			any = TRUE;
		}
	}
	return any;
}

void entry_show(GtkTextView *v, WnEntry *e, int scope, int size, int most)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer(v);
	make_tags(v, size);
	gtk_text_buffer_set_text(b, "", 0);
	head(b, e);
	if (scope == SCOPE_ALL)
		put(b, "DICTIONARY\n", "section", NULL);
	if (scope != SCOPE_THESAURUS)
		dictionary(b, e, most);
	if (scope == SCOPE_ALL)
		put(b, "THESAURUS\n", "section", NULL);
	if (scope != SCOPE_DICTIONARY && !thesaurus(b, e, most)) {
		char *n = g_strdup_printf("The thesaurus has no other words for \xe2\x80\x9c%s\xe2\x80\x9d.\n", e->word);
		put(b, n, "note", NULL);
		g_free(n);
	}
	GtkTextIter start;
	gtk_text_buffer_get_start_iter(b, &start);
	gtk_text_buffer_place_cursor(b, &start);
	gtk_text_view_scroll_to_iter(v, &start, 0, FALSE, 0, 0);
}

void entry_message(GtkTextView *v, const char *title, const char *text, int size)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer(v);
	make_tags(v, size);
	gtk_text_buffer_set_text(b, "", 0);
	if (title) {
		put(b, title, "head", NULL);
		put(b, "\n", NULL, NULL);
	}
	if (text)
		put(b, text, "note", NULL);
}

/* ---- Links ---- */

typedef struct {
	void (*go)(GtkTextView *v, const char *word, gpointer data);
	gpointer data;
} Links;

static char *link_at(GtkTextView *v, double x, double y)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer(v);
	GtkTextTag *link = tag(b, "link");
	int bx, by;
	GtkTextIter it;
	if (!link)
		return NULL;
	gtk_text_view_window_to_buffer_coords(v, GTK_TEXT_WINDOW_TEXT, (int)x, (int)y, &bx, &by);   /* (the events come in the text's own window) */
	if (!gtk_text_view_get_iter_at_location(v, &it, bx, by) || !gtk_text_iter_has_tag(&it, link))
		return NULL;
	GtkTextIter s = it, e = it;
	if (!gtk_text_iter_starts_tag(&s, link))
		gtk_text_iter_backward_to_tag_toggle(&s, link);
	gtk_text_iter_forward_to_tag_toggle(&e, link);
	return gtk_text_buffer_get_text(b, &s, &e, FALSE);
}

static gboolean on_release(GtkWidget *w, GdkEventButton *ev, Links *l)
{
	GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w));
	if (ev->button != 1 || gtk_text_buffer_get_has_selection(b))
		return FALSE;              /* (a drag that chose some text: not a click) */
	char *word = link_at(GTK_TEXT_VIEW(w), ev->x, ev->y);
	if (word)
		l->go(GTK_TEXT_VIEW(w), word, l->data);
	g_free(word);
	return FALSE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *ev, Links *l)
{
	(void)l;
	char *word = link_at(GTK_TEXT_VIEW(w), ev->x, ev->y);
	GdkWindow *win = gtk_text_view_get_window(GTK_TEXT_VIEW(w), GTK_TEXT_WINDOW_TEXT);
	static GdkCursor *hand, *text;
	if (!hand) {
		hand = gdk_cursor_new_from_name(gtk_widget_get_display(w), "pointer");
		text = gdk_cursor_new_from_name(gtk_widget_get_display(w), "text");
	}
	gdk_window_set_cursor(win, word ? hand : text);
	g_free(word);
	return FALSE;
}

void entry_links(GtkTextView *v, void (*go)(GtkTextView *v, const char *word, gpointer data), gpointer data)
{
	Links *l = g_new0(Links, 1);
	l->go = go;
	l->data = data;
	g_object_set_data_full(G_OBJECT(v), "links", l, g_free);
	gtk_widget_add_events(GTK_WIDGET(v), GDK_POINTER_MOTION_MASK);
	g_signal_connect(v, "button-release-event", G_CALLBACK(on_release), l);
	g_signal_connect(v, "motion-notify-event", G_CALLBACK(on_motion), l);
}
