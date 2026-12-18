/* SPDX-License-Identifier: GPL-2.0-or-later */
/* WordNet's files, searched where they lie (see wn.h).
 *
 *   index.POS   one line a word, sorted: "lemma pos n_synsets n_ptrs ptrs... n_senses
 *               n_tagged offset offset...", each offset a line of data.POS, commonest first
 *   data.POS    one line a meaning: its words, its links to others (antonyms, similar,
 *               broader...) and its gloss: "definition; "example"; "example""
 *   POS.exc     irregular forms: "ran run", "mice mouse"
 *
 * Lines are found by binary search on byte offsets in the mapped file, so a lookup reads
 * a handful of pages and nothing is ever loaded whole. */
#include "wn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	GMappedFile *m;
	const char *p;
	gsize n;
} File;

static File idx[4], dat[4], exc[4], pron;
static const char POS[] = "nvar";
static const char *const FILES[] = {"noun", "verb", "adj", "adv"};
static char *where;
static int state;               /* 0 not tried, 1 open, -1 none */

static int pos_index(char c)
{
	switch (c) {
	case 'n': return 0;
	case 'v': return 1;
	case 'a':
	case 's': return 2;
	case 'r': return 3;
	}
	return -1;
}

const char *wn_pos_name(char pos)
{
	switch (pos) {
	case 'n': return "noun";
	case 'v': return "verb";
	case 'a':
	case 's': return "adjective";
	case 'r': return "adverb";
	}
	return "";
}

static void map(File *f, const char *dir, const char *name)
{
	char *path = g_build_filename(dir, name, NULL);
	f->m = g_mapped_file_new(path, FALSE, NULL);
	g_free(path);
	if (f->m) {
		f->p = g_mapped_file_get_contents(f->m);   /* (NULL for an empty file: as none) */
		f->n = f->p ? g_mapped_file_get_length(f->m) : 0;
	}
}

gboolean wn_open(void)
{
	if (state)
		return state > 0;
	const char *dirs[] = {g_getenv("G4_DICTIONARY_DIR"), "/usr/share/g4linux/dictionary", "/usr/share/wordnet/dict", "/usr/share/wordnet"};
	for (guint i = 0; i < G_N_ELEMENTS(dirs) && !where; i++) {
		if (!dirs[i])
			continue;
		char *t = g_build_filename(dirs[i], "index.noun", NULL);
		if (g_file_test(t, G_FILE_TEST_EXISTS))
			where = g_strdup(dirs[i]);
		g_free(t);
	}
	state = -1;
	if (!where)
		return FALSE;
	for (int i = 0; i < 4; i++) {
		char n[16];
		snprintf(n, sizeof n, "index.%s", FILES[i]);
		map(&idx[i], where, n);
		snprintf(n, sizeof n, "data.%s", FILES[i]);
		map(&dat[i], where, n);
		snprintf(n, sizeof n, "%s.exc", FILES[i]);
		map(&exc[i], where, n);
	}
	map(&pron, where, "pronounce");
	if (!pron.p)
		map(&pron, "/usr/share/g4linux/dictionary", "pronounce");
	state = idx[0].p && dat[0].p ? 1 : -1;
	return state > 0;
}

/* (The words are an App Store add-on: installed since the last look, they're found.) */
void wn_forget(void)
{
	if (state < 0 && !where)
		state = 0;
}

const char *wn_where(void)
{
	return where;
}

/* ---- Finding lines ---- */

static const char *line_end(const File *f, const char *l)
{
	const char *e = memchr(l, '\n', f->p + f->n - l);
	return e ? e : f->p + f->n;
}

/* A line's first word against key, the end of the word sorting before any letter (as
 * the files are sorted: bytewise, whole lines). */
static int lemma_cmp(const char *l, const char *end, const char *key, gsize klen)
{
	for (gsize i = 0;; i++) {
		int a = l + i < end && l[i] != ' ' && l[i] != '\n' ? (unsigned char)l[i] : -1;
		int b = i < klen ? (unsigned char)key[i] : -1;
		if (a != b)
			return a < b ? -1 : 1;
		if (a < 0)
			return 0;
	}
}

/* The first line whose word is key or after it. (The licence at the top of an index
 * begins with spaces, so sorts first, and is passed over like any line before key.) */
static gsize lower_bound(const File *f, const char *key, gsize klen)
{
	gsize lo = 0, hi = f->n;
	while (lo < hi) {
		gsize s = lo + (hi - lo) / 2;
		while (s > lo && f->p[s - 1] != '\n')
			s--;
		if (lemma_cmp(f->p + s, f->p + f->n, key, klen) < 0)
			lo = (gsize)(line_end(f, f->p + s) - f->p) + 1;
		else
			hi = s;
	}
	return MIN(lo, f->n);
}

static const char *find(const File *f, const char *key)
{
	if (!f->p)
		return NULL;
	gsize klen = strlen(key), at = lower_bound(f, key, klen);
	return at < f->n && !lemma_cmp(f->p + at, f->p + f->n, key, klen) ? f->p + at : NULL;
}

/* As WordNet writes its words: lower case, "_" for spaces. (A typographer's apostrophe
 * as the plain one.) */
static char *key_of(const char *word)
{
	char *low = g_utf8_strdown(word, -1);
	GString *s = g_string_new(NULL);
	gboolean gap = FALSE;
	for (const char *c = low; *c; c++) {
		if (*c == ' ' || *c == '\t' || *c == '\n' || *c == '_') {
			gap = s->len > 0;
			continue;
		}
		if (gap)
			g_string_append_c(s, '_');
		gap = FALSE;
		if (!strncmp(c, "\xe2\x80\x99", 3)) {
			g_string_append_c(s, '\'');
			c += 2;
		} else
			g_string_append_c(s, *c);
	}
	g_free(low);
	return g_string_free(s, FALSE);
}

static char *shown(const char *key, gsize n)
{
	char *w = g_strndup(key, n);
	for (char *c = w; *c; c++)
		if (*c == '_')
			*c = ' ';
	return w;
}

/* ---- Reading a line's fields ---- */

typedef struct {
	const char *p, *end;
} Tok;

static gboolean tok(Tok *t, const char **s, gsize *n)
{
	while (t->p < t->end && *t->p == ' ')
		t->p++;
	if (t->p >= t->end)
		return FALSE;
	*s = t->p;
	while (t->p < t->end && *t->p != ' ')
		t->p++;
	*n = (gsize)(t->p - *s);
	return TRUE;
}

static long tok_num(Tok *t, int base)
{
	const char *s;
	gsize n;
	char buf[16];
	if (!tok(t, &s, &n))
		return -1;
	n = MIN(n, sizeof buf - 1);
	memcpy(buf, s, n);
	buf[n] = 0;
	return strtol(buf, NULL, base);
}

typedef struct {
	char sym[3];      /* "!" antonym, "&" similar, "@" broader, ... */
	long off;
	char pos;
	int src, dst;     /* for a link between two words (not whole meanings): their numbers */
} Ptr;

typedef struct {
	char type;        /* n v a s r */
	GPtrArray *words; /* char*, as written, with spaces */
	GArray *ptrs;     /* Ptr */
	char *gloss;
} Synset;

static void synset_free(Synset *y)
{
	if (!y)
		return;
	g_ptr_array_unref(y->words);
	if (y->ptrs)
		g_array_unref(y->ptrs);
	g_free(y->gloss);
	g_free(y);
}

/* "line of data.POS at off: "offset lexfile type n_words (word lexid)... n_ptrs
 * (sym offset pos srcdst)... [frames] | gloss" */
static Synset *synset_read(int pi, long off, gboolean full)
{
	const File *f = pi >= 0 ? &dat[pi] : NULL;
	if (!f || !f->p || off < 0 || (gsize)off >= f->n)
		return NULL;
	const char *l = f->p + off, *e = line_end(f, l), *s;
	gsize n;
	Tok t = {l, e};
	if (tok_num(&t, 10) != off)
		return NULL;            /* (not the start of its own line: a bad offset) */
	tok(&t, &s, &n);            /* (its lexicographer's file) */
	if (!tok(&t, &s, &n))
		return NULL;
	Synset *y = g_new0(Synset, 1);
	y->type = s[0];
	y->words = g_ptr_array_new_with_free_func(g_free);
	long wc = tok_num(&t, 16);
	for (long i = 0; i < wc && tok(&t, &s, &n); i++) {
		char *w = shown(s, n);
		char *mark = strchr(w, '(');      /* adjectives' "(a)", "(p)", "(ip)" */
		if (mark && mark > w && g_str_has_suffix(w, ")"))
			*mark = 0;
		g_ptr_array_add(y->words, w);
		tok(&t, &s, &n);                  /* (its lexical id) */
	}
	if (!full)
		return y;
	y->ptrs = g_array_new(FALSE, TRUE, sizeof(Ptr));
	long pc = tok_num(&t, 10);
	for (long i = 0; i < pc; i++) {
		Ptr p = {{0}, 0, 0, 0, 0};
		if (!tok(&t, &s, &n))
			break;
		memcpy(p.sym, s, MIN(n, 2));
		p.off = tok_num(&t, 10);
		if (tok(&t, &s, &n))
			p.pos = s[0];
		long st = tok_num(&t, 16);
		p.src = (int)(st >> 8) & 0xff;
		p.dst = (int)st & 0xff;
		g_array_append_val(y->ptrs, p);
	}
	const char *bar = memchr(t.p, '|', (gsize)(e - t.p));
	if (bar) {
		bar++;
		while (bar < e && *bar == ' ')
			bar++;
		const char *ge = e;
		while (ge > bar && (ge[-1] == ' ' || ge[-1] == '\r'))
			ge--;
		y->gloss = g_strndup(bar, (gsize)(ge - bar));
	}
	return y;
}

/* "definition; "an example"; "another"" (a few begin with their examples) */
static void split_gloss(const char *g, char **def, GPtrArray *examples)
{
	const char *q = strchr(g, '"');
	char *d = g_strndup(g, q ? (gsize)(q - g) : strlen(g));
	g_strstrip(d);
	gsize n = strlen(d);
	while (n && (d[n - 1] == ';' || d[n - 1] == ' ' || d[n - 1] == ':'))
		d[--n] = 0;
	*def = d;
	while (q) {
		const char *e = strchr(q + 1, '"');
		if (!e)
			break;
		if (e > q + 1)
			g_ptr_array_add(examples, g_strndup(q + 1, (gsize)(e - q - 1)));
		q = strchr(e + 1, '"');
	}
}

/* ---- Forms: "ran" of run, "mice" of mouse, "dogs" of dog ---- */

static const struct {
	const char *suf, *add;
	int pi;
} rules[] = {
	{"s", "", 0},   {"ses", "s", 0}, {"xes", "x", 0}, {"zes", "z", 0}, {"ches", "ch", 0}, {"shes", "sh", 0},
	{"men", "man", 0}, {"ies", "y", 0},
	{"s", "", 1},   {"ies", "y", 1}, {"es", "e", 1},  {"es", "", 1},  {"ed", "e", 1},   {"ed", "", 1},
	{"ing", "e", 1}, {"ing", "", 1},
	{"er", "", 2},  {"est", "", 2},  {"er", "e", 2},  {"est", "e", 2},
};

static gboolean has(GPtrArray *a, const char *s)
{
	for (guint i = 0; i < a->len; i++)
		if (!strcmp(a->pdata[i], s))
			return TRUE;
	return FALSE;
}

static void add_base(GPtrArray *out, int pi, char *b, const char *key)
{
	if (strcmp(b, key) && find(&idx[pi], b) && !has(out, b))
		g_ptr_array_add(out, b);
	else
		g_free(b);
}

static gboolean consonant(char c)
{
	return g_ascii_isalpha(c) && !strchr("aeiou", c);
}

/* The words (keys) in part of speech pi that key is a form of, not key itself. */
static void bases(const char *key, int pi, GPtrArray *out)
{
	const char *l = find(&exc[pi], key), *s;
	gsize n, kl = strlen(key);
	if (l) {
		Tok t = {l, line_end(&exc[pi], l)};
		tok(&t, &s, &n);
		while (tok(&t, &s, &n))
			add_base(out, pi, g_strndup(s, n), key);
	}
	for (guint i = 0; i < G_N_ELEMENTS(rules); i++) {
		gsize sl = strlen(rules[i].suf);
		if (rules[i].pi != pi || kl <= sl || !g_str_has_suffix(key, rules[i].suf))
			continue;
		char *stem = g_strndup(key, kl - sl);
		add_base(out, pi, g_strconcat(stem, rules[i].add, NULL), key);
		/* "running": runn, run; "bigger": bigg, big */
		gsize m = strlen(stem);
		if (!*rules[i].add && m >= 3 && stem[m - 1] == stem[m - 2] && consonant(stem[m - 1]))
			add_base(out, pi, g_strndup(stem, m - 1), key);
		g_free(stem);
	}
}

char *wn_base(const char *word)
{
	if (!wn_open())
		return NULL;
	char *key = key_of(word), *r = NULL;
	gboolean found = FALSE;
	for (int pi = 0; pi < 4; pi++)
		found |= find(&idx[pi], key) != NULL;
	for (int pi = 0; pi < 4 && !found && !r; pi++) {
		GPtrArray *b = g_ptr_array_new_with_free_func(g_free);
		bases(key, pi, b);
		if (b->len)
			r = shown(b->pdata[0], strlen(b->pdata[0]));
		g_ptr_array_unref(b);
	}
	g_free(key);
	return r;
}

/* ---- An entry ---- */

static void sense_free(WnSense *s)
{
	g_free(s->def);
	g_ptr_array_unref(s->examples);
	g_ptr_array_unref(s->synonyms);
	g_ptr_array_unref(s->similar);
	g_ptr_array_unref(s->antonyms);
	g_ptr_array_unref(s->broader);
	g_free(s);
}

static void part_free(WnPart *p)
{
	g_ptr_array_unref(p->senses);
	g_free(p);
}

void wn_entry_free(WnEntry *e)
{
	if (!e)
		return;
	g_free(e->word);
	g_free(e->asked);
	g_free(e->pron);
	g_ptr_array_unref(e->parts);
	g_ptr_array_unref(e->forms);
	g_free(e);
}

static void add_once(GPtrArray *a, const char *w)
{
	if (w && !has(a, w))
		g_ptr_array_add(a, g_strdup(w));
}

/* The word a link points at (or its meaning's first word). */
static void add_target(GPtrArray *a, const Ptr *p, gboolean word_link)
{
	Synset *t = synset_read(pos_index(p->pos), p->off, FALSE);
	if (t && t->words->len) {
		int w = word_link && p->dst > 0 && p->dst <= (int)t->words->len ? p->dst - 1 : 0;
		add_once(a, t->words->pdata[w]);
	}
	synset_free(t);
}

static WnSense *sense_of(Synset *y, int pi, const char *key, char **written)
{
	WnSense *s = g_new0(WnSense, 1);
	s->pos = POS[pi];
	s->examples = g_ptr_array_new_with_free_func(g_free);
	s->synonyms = g_ptr_array_new_with_free_func(g_free);
	s->similar = g_ptr_array_new_with_free_func(g_free);
	s->antonyms = g_ptr_array_new_with_free_func(g_free);
	s->broader = g_ptr_array_new_with_free_func(g_free);
	split_gloss(y->gloss ? y->gloss : "", &s->def, s->examples);
	int me = 0;   /* our word's number in the meaning (1...) */
	for (guint i = 0; i < y->words->len; i++) {
		char *k = key_of(y->words->pdata[i]);
		if (!me && !strcmp(k, key)) {
			me = (int)i + 1;
			if (written && !*written)
				*written = g_strdup(y->words->pdata[i]);
		} else
			add_once(s->synonyms, y->words->pdata[i]);
		g_free(k);
	}
	for (guint i = 0; i < y->ptrs->len; i++) {
		const Ptr *p = &g_array_index(y->ptrs, Ptr, i);
		if (p->sym[0] == '!' && (p->src == 0 || p->src == me))
			add_target(s->antonyms, p, TRUE);
		else if (p->sym[0] == '&' && s->similar->len < 8)
			add_target(s->similar, p, FALSE);
		else if (p->sym[0] == '@' && s->broader->len < 2)
			add_target(s->broader, p, FALSE);
	}
	/* An adjective like "speedy" has its opposite through the one it's like ("fast": slow). */
	if (y->type == 's' && !s->antonyms->len)
		for (guint i = 0; i < y->ptrs->len; i++) {
			const Ptr *p = &g_array_index(y->ptrs, Ptr, i);
			if (p->sym[0] != '&')
				continue;
			Synset *head = synset_read(pos_index(p->pos), p->off, TRUE);
			for (guint j = 0; head && j < head->ptrs->len; j++)
				if (g_array_index(head->ptrs, Ptr, j).sym[0] == '!')
					add_target(s->antonyms, &g_array_index(head->ptrs, Ptr, j), TRUE);
			synset_free(head);
			break;
		}
	return s;
}

/* index line: "lemma pos n_synsets n_ptrs (ptr)... n_senses n_tagged offset..." */
static WnPart *part_of(int pi, const char *l, const char *key, char **written)
{
	Tok t = {l, line_end(&idx[pi], l)};
	const char *s;
	gsize n;
	tok(&t, &s, &n);
	tok(&t, &s, &n);
	long sc = tok_num(&t, 10), pc = tok_num(&t, 10);
	for (long i = 0; i < pc; i++)
		tok(&t, &s, &n);
	tok(&t, &s, &n);
	tok(&t, &s, &n);
	WnPart *p = g_new0(WnPart, 1);
	p->pos = POS[pi];
	p->senses = g_ptr_array_new_with_free_func((GDestroyNotify)sense_free);
	for (long i = 0; i < sc; i++) {
		Synset *y = synset_read(pi, tok_num(&t, 10), TRUE);
		if (y)
			g_ptr_array_add(p->senses, sense_of(y, pi, key, written));
		synset_free(y);
	}
	return p;
}

WnEntry *wn_lookup(const char *word)
{
	if (!word || !wn_open())
		return NULL;
	char *key = key_of(word), *head = NULL;
	gboolean found = FALSE;
	for (int pi = 0; pi < 4; pi++)
		found |= find(&idx[pi], key) != NULL;
	if (found)
		head = g_strdup(key);
	for (int pi = 0; pi < 4 && !head; pi++) {
		GPtrArray *b = g_ptr_array_new_with_free_func(g_free);
		bases(key, pi, b);
		if (b->len)
			head = g_strdup(b->pdata[0]);
		g_ptr_array_unref(b);
	}
	if (!head || !*head) {
		g_free(key);
		g_free(head);
		return NULL;
	}
	WnEntry *e = g_new0(WnEntry, 1);
	e->parts = g_ptr_array_new_with_free_func((GDestroyNotify)part_free);
	e->forms = g_ptr_array_new_with_free_func(g_free);
	if (!found)
		e->asked = g_strstrip(g_strdup(word));
	for (int pi = 0; pi < 4; pi++) {
		const char *l = find(&idx[pi], head);
		if (l)
			g_ptr_array_add(e->parts, part_of(pi, l, head, &e->word));
	}
	if (!e->word)
		e->word = shown(head, strlen(head));
	/* "saw": a noun and a verb, and also the past of see */
	if (found)
		for (int pi = 0; pi < 4; pi++) {
			GPtrArray *b = g_ptr_array_new_with_free_func(g_free);
			bases(head, pi, b);
			for (guint i = 0; i < b->len; i++) {
				char *w = shown(b->pdata[i], strlen(b->pdata[i]));
				g_ptr_array_add(e->forms, g_strdup_printf("%s (%s)", w, wn_pos_name(POS[pi])));
				g_free(w);
			}
			g_ptr_array_unref(b);
		}
	e->pron = wn_pronounce(e->word);
	g_free(key);
	g_free(head);
	return e;
}

/* ---- Words beginning with... ---- */

typedef struct {
	char *word;
	char *ck;
} Ranked;

static gint cmp_bytes(gconstpointer a, gconstpointer b, gpointer u)
{
	(void)u;
	return strcmp(a, b);
}

static gint by_collation(gconstpointer a, gconstpointer b)
{
	const Ranked *x = a, *y = b;
	int r = strcmp(x->ck, y->ck);
	return r ? r : strcmp(x->word, y->word);
}

GPtrArray *wn_prefix(const char *prefix, int max, int *found)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	*found = 0;
	if (!prefix || !wn_open())
		return out;
	char *key = key_of(prefix);
	gsize kl = strlen(key);
	if (!kl) {
		g_free(key);
		return out;
	}
	/* Each index's run of them, merged and each word once (bytewise: the files' order). */
	GTree *all = g_tree_new_full(cmp_bytes, NULL, g_free, NULL);
	for (int pi = 0; pi < 4; pi++) {
		const File *f = &idx[pi];
		if (!f->p)
			continue;
		gsize at = lower_bound(f, key, kl);
		while (at < f->n && g_tree_nnodes(all) < 5000) {
			const char *l = f->p + at, *e = line_end(f, l), *sp = memchr(l, ' ', (gsize)(e - l));
			gsize n = sp ? (gsize)(sp - l) : (gsize)(e - l);
			if (n < kl || memcmp(l, key, kl))
				break;
			char *w = g_strndup(l, n);
			if (g_tree_lookup_extended(all, w, NULL, NULL))
				g_free(w);
			else
				g_tree_insert(all, w, w);
			at = (gsize)(e - f->p) + 1;
		}
	}
	*found = g_tree_nnodes(all);
	/* The first max of them, in the order a dictionary has them (punctuation and spaces
	 * aside: "computer, computer-aided, computer animation"). */
	GArray *r = g_array_new(FALSE, FALSE, sizeof(Ranked));
	GTreeNode *node = g_tree_node_first(all);
	for (int i = 0; node && i < max; i++, node = g_tree_node_next(node)) {
		const char *k = g_tree_node_key(node);
		Ranked x = {shown(k, strlen(k)), NULL};
		x.ck = g_utf8_collate_key(x.word, -1);
		g_array_append_val(r, x);
	}
	g_array_sort(r, by_collation);
	for (guint i = 0; i < r->len; i++) {
		g_ptr_array_add(out, g_array_index(r, Ranked, i).word);
		g_free(g_array_index(r, Ranked, i).ck);
	}
	g_array_unref(r);
	g_tree_unref(all);
	g_free(key);
	return out;
}

/* ---- Saying it: CMU's ARPAbet as IPA ---- */

static const struct {
	const char *a, *ipa;
} PHONES[] = {
	{"AA", "\xc9\x91"}, {"AE", "\xc3\xa6"}, {"AH", "\xca\x8c"}, {"AO", "\xc9\x94"}, {"AW", "a\xca\x8a"}, {"AY", "a\xc9\xaa"},
	{"EH", "\xc9\x9b"}, {"ER", "\xc9\x9cr"}, {"EY", "e\xc9\xaa"}, {"IH", "\xc9\xaa"}, {"IY", "i"}, {"OW", "o\xca\x8a"},
	{"OY", "\xc9\x94\xc9\xaa"}, {"UH", "\xca\x8a"}, {"UW", "u"}, {"B", "b"}, {"CH", "t\xca\x83"}, {"D", "d"},
	{"DH", "\xc3\xb0"}, {"F", "f"}, {"G", "\xc9\xa1"}, {"HH", "h"}, {"JH", "d\xca\x92"}, {"K", "k"}, {"L", "l"},
	{"M", "m"}, {"N", "n"}, {"NG", "\xc5\x8b"}, {"P", "p"}, {"R", "r"}, {"S", "s"}, {"SH", "\xca\x83"}, {"T", "t"},
	{"TH", "\xce\xb8"}, {"V", "v"}, {"W", "w"}, {"Y", "j"}, {"Z", "z"}, {"ZH", "\xca\x92"},
};

/* The consonants a syllable may begin with, so the stress mark goes where it's heard:
 * com-PU-ter (kəmˈpjutər), not comp-U-ter. */
static const char *const ONSETS[] = {
	"P L", "P R", "B L", "B R", "T R", "D R", "K L", "K R", "G L", "G R", "F L", "F R", "TH R", "SH R",
	"S P", "S T", "S K", "S M", "S N", "S L", "S W", "T W", "D W", "K W", "G W", "TH W",
	"P Y", "B Y", "K Y", "G Y", "M Y", "F Y", "V Y", "HH Y",
	"S P L", "S P R", "S T R", "S K R", "S K W", "S P Y", "S K Y",
};

static gboolean vowel(const char *ph)
{
	return g_ascii_isdigit(ph[strlen(ph) - 1]);
}

static gboolean onset(char **ph, int from, int to)
{
	if (to - from == 1)
		return strcmp(ph[from], "NG") != 0;
	GString *j = g_string_new(NULL);
	for (int i = from; i < to; i++)
		g_string_append_printf(j, i > from ? " %s" : "%s", ph[i]);
	gboolean ok = FALSE;
	for (guint i = 0; i < G_N_ELEMENTS(ONSETS) && !ok; i++)
		ok = !strcmp(ONSETS[i], j->str);
	g_string_free(j, TRUE);
	return ok;
}

static void ipa_of(const char *phones, GString *out)
{
	char **ph = g_strsplit(phones, " ", -1);
	int n = 0, vowels = 0;
	for (; ph[n]; n++)
		vowels += *ph[n] && vowel(ph[n]);
	char *mark = g_new0(char, n + 1);     /* before each phone: 1 primary stress, 2 secondary */
	for (int i = 0; i < n && vowels > 1; i++) {
		if (!*ph[i] || !vowel(ph[i]))
			continue;
		char st = ph[i][strlen(ph[i]) - 1];
		if (st != '1' && st != '2')
			continue;
		int k = i - 1;
		while (k >= 0 && *ph[k] && !vowel(ph[k]))
			k--;
		int at = i;
		if (k < 0)
			at = 0;
		else
			for (int len = MIN(3, i - k - 1); len > 0; len--)
				if (onset(ph, i - len, i)) {
					at = i - len;
					break;
				}
		mark[at] = st == '1' ? 1 : 2;
	}
	for (int i = 0; i < n; i++) {
		if (!*ph[i])
			continue;
		if (mark[i])
			g_string_append(out, mark[i] == 1 ? "\xcb\x88" : "\xcb\x8c");
		char base[4] = {0};
		gsize bl = strcspn(ph[i], "012");
		memcpy(base, ph[i], MIN(bl, 3));
		char st = ph[i][bl];
		if (!strcmp(base, "AH") && st == '0')
			g_string_append(out, "\xc9\x99");          /* ə */
		else if (!strcmp(base, "ER") && st == '0')
			g_string_append(out, "\xc9\x99r");         /* ər */
		else
			for (guint j = 0; j < G_N_ELEMENTS(PHONES); j++)
				if (!strcmp(PHONES[j].a, base)) {
					g_string_append(out, PHONES[j].ipa);
					break;
				}
	}
	g_free(mark);
	g_strfreev(ph);
}

char *wn_pronounce(const char *word)
{
	if (!wn_open() || !pron.p || !word)
		return NULL;
	char *low = g_utf8_strdown(word, -1);
	char **parts = g_strsplit_set(low, " _", -1);
	GString *out = g_string_new(NULL);
	gboolean ok = TRUE;
	for (int i = 0; parts[i] && ok; i++) {
		if (!*parts[i])
			continue;
		const char *l = find(&pron, parts[i]);
		ok = l != NULL;
		if (l) {
			const char *e = line_end(&pron, l), *sp = memchr(l, ' ', (gsize)(e - l));
			char *phones = sp ? g_strndup(sp + 1, (gsize)(e - sp - 1)) : g_strdup(""), *hash = strchr(phones, '#');
			if (hash)
				*hash = 0;     /* (a comment: "# place, danish") */
			if (out->len)
				g_string_append_c(out, ' ');
			ipa_of(g_strstrip(phones), out);
			g_free(phones);
		}
	}
	g_strfreev(parts);
	g_free(low);
	if (!ok || !out->len) {
		g_string_free(out, TRUE);
		return NULL;
	}
	return g_string_free(out, FALSE);
}
