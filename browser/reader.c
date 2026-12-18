/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * reader.c: the browser's Reader. The article in a page, taken from the HTML the server sent
 * (none of the page's scripts run: on a G4 they're most of a page's cost), and shown as plain
 * HTML in G4 Linux's type.
 *
 * How the article is found, in order:
 *   1. a recipe in the page's structured data (schema.org Recipe in JSON-LD, which recipe
 *      sites carry for search engines): the ingredients and method, without the life story;
 *   2. the page itself: the way Mozilla's Readability does it, rewritten here in C over
 *      libxml2's HTML parser. Navigation, sharing, comments and the like are dropped by
 *      their names; each paragraph scores its parent and grandparent (longer, and with
 *      commas, scores more); a container's score is cut by how much of its text is links;
 *      the best container is taken, with its siblings that score well too; what's left in
 *      it that looks like a list of links or a box of pictures is dropped;
 *   3. the article's text in the structured data (articleBody), when the page gives too
 *      little (a page drawn by scripts).
 * What's written out is only plain tags (paragraphs, headings, lists, quotes, tables,
 * pictures and links) with their addresses made absolute: no scripts, styles or events.
 */
#include "reader.h"
#include <libxml/HTMLparser.h>
#include <libxml/uri.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- A small JSON reader, for the pages' structured data (schema.org, in JSON-LD) ---- */

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JType;
typedef struct J {
	JType t;
	char *s;          /* a string, or a number's or literal's text */
	GPtrArray *v;     /* an array's items, or an object's values */
	GPtrArray *k;     /* an object's keys */
} J;

static void j_free(J *j)
{
	if (!j)
		return;
	g_free(j->s);
	if (j->v)
		g_ptr_array_free(j->v, TRUE);
	if (j->k)
		g_ptr_array_free(j->k, TRUE);
	g_free(j);
}

static void j_space(const char **p, const char *e)
{
	while (*p < e && g_ascii_isspace(**p))
		(*p)++;
}

static char *j_string(const char **p, const char *e)
{
	GString *s = g_string_new(NULL);
	(*p)++;
	while (*p < e && **p != '"') {
		char c = *(*p)++;
		if (c != '\\' || *p >= e) {
			g_string_append_c(s, c);
			continue;
		}
		c = *(*p)++;
		if (c == 'n')
			g_string_append_c(s, '\n');
		else if (c == 't' || c == 'r')
			g_string_append_c(s, ' ');
		else if (c == 'u' && e - *p >= 4) {
			char hex[5] = {0};
			memcpy(hex, *p, 4);
			*p += 4;
			gunichar u = strtoul(hex, NULL, 16);
			if (u >= 0xD800 && u < 0xDC00 && e - *p >= 6 && (*p)[0] == '\\' && (*p)[1] == 'u') {
				memcpy(hex, *p + 2, 4);
				gunichar lo = strtoul(hex, NULL, 16);
				if (lo >= 0xDC00 && lo < 0xE000) {
					u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
					*p += 6;
				}
			}
			if (g_unichar_validate(u) && u)
				g_string_append_unichar(s, u);
		} else if (c != 'b' && c != 'f') {
			g_string_append_c(s, c);   /* \" \\ \/ */
		}
	}
	if (*p < e)
		(*p)++;
	return g_string_free(s, FALSE);
}

static J *j_value(const char **p, const char *e, int depth)
{
	j_space(p, e);
	if (*p >= e || depth > 48)
		return NULL;
	J *j = g_new0(J, 1);
	char c = **p;
	if (c == '{' || c == '[') {
		char close = c == '{' ? '}' : ']';
		j->t = c == '{' ? J_OBJ : J_ARR;
		j->v = g_ptr_array_new_with_free_func((GDestroyNotify)j_free);
		if (j->t == J_OBJ)
			j->k = g_ptr_array_new_with_free_func(g_free);
		(*p)++;
		for (;;) {
			j_space(p, e);
			if (*p >= e)
				break;
			if (**p == close) {
				(*p)++;
				return j;
			}
			if (**p == ',') {   /* (a trailing comma too: pages have them) */
				(*p)++;
				continue;
			}
			char *key = NULL;
			if (j->t == J_OBJ) {
				if (**p != '"')
					break;
				key = j_string(p, e);
				j_space(p, e);
				if (*p >= e || **p != ':') {
					g_free(key);
					break;
				}
				(*p)++;
			}
			J *val = j_value(p, e, depth + 1);
			if (!val) {
				g_free(key);
				break;
			}
			if (key)
				g_ptr_array_add(j->k, key);
			g_ptr_array_add(j->v, val);
		}
		j_free(j);
		return NULL;
	}
	if (c == '"') {
		j->t = J_STR;
		j->s = j_string(p, e);
		return j;
	}
	const char *start = *p;
	while (*p < e && !strchr(",]}: \t\r\n", **p))
		(*p)++;
	if (*p == start) {
		j_free(j);
		return NULL;
	}
	j->s = g_strndup(start, *p - start);
	j->t = !strcmp(j->s, "null") ? J_NULL : !strcmp(j->s, "true") || !strcmp(j->s, "false") ? J_BOOL : J_NUM;
	return j;
}

static J *j_get(J *o, const char *key)
{
	if (!o || o->t != J_OBJ)
		return NULL;
	for (guint i = 0; i < o->k->len; i++)
		if (!strcmp(o->k->pdata[i], key))
			return o->v->pdata[i];
	return NULL;
}

/* A string: itself, the first of an array, or an object's name, url or text. */
static const char *j_text(J *j)
{
	if (!j)
		return NULL;
	if (j->t == J_STR)
		return j->s;
	if (j->t == J_ARR && j->v->len)
		return j_text(j->v->pdata[0]);
	if (j->t == J_OBJ) {
		const char *s = j_text(j_get(j, "name"));
		if (!s)
			s = j_text(j_get(j, "url"));
		if (!s)
			s = j_text(j_get(j, "text"));
		return s;
	}
	return NULL;
}

static gboolean j_is_type(J *o, gboolean (*match)(const char *))
{
	J *t = j_get(o, "@type");
	if (t && t->t == J_STR)
		return match(t->s);
	if (t && t->t == J_ARR)
		for (guint i = 0; i < t->v->len; i++) {
			J *x = t->v->pdata[i];
			if (x->t == J_STR && match(x->s))
				return TRUE;
		}
	return FALSE;
}

static gboolean is_article_type(const char *t)
{
	return g_str_has_suffix(t, "Article") || !strcmp(t, "BlogPosting") || !strcmp(t, "Report");
}

static gboolean is_recipe_type(const char *t)
{
	return !strcmp(t, "Recipe");
}

static gboolean is_list_type(const char *t)
{
	return !strcmp(t, "ItemList") || !strcmp(t, "BreadcrumbList") || !strcmp(t, "SiteNavigationElement");
}

/* The first object of a kind, anywhere in the data (but not in a list of other pages). */
static J *j_find(J *j, gboolean (*match)(const char *), int depth)
{
	if (!j || depth > 12 || (j->t != J_OBJ && j->t != J_ARR))
		return NULL;
	if (j->t == J_OBJ) {
		if (j_is_type(j, match))
			return j;
		if (j_is_type(j, is_list_type))
			return NULL;
	}
	for (guint i = 0; i < j->v->len; i++) {
		J *found = j_find(j->v->pdata[i], match, depth + 1);
		if (found)
			return found;
	}
	return NULL;
}

/* ---- Text ---- */

/* Characters of text, a run of white space counting one; and commas. */
static int count_text(const char *s, int *commas)
{
	int n = 0;
	gboolean space = TRUE;
	for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
		if ((*p & 0xC0) == 0x80)
			continue;
		if (g_ascii_isspace(*p)) {
			if (!space)
				n++;
			space = TRUE;
			continue;
		}
		space = FALSE;
		n++;
		if (*p == ',' && commas)
			(*commas)++;
	}
	return n;
}

static int count_words(const char *s)
{
	int n = 0;
	gboolean space = TRUE;
	for (const char *p = s; p && *p; p++) {
		if (g_ascii_isspace(*p))
			space = TRUE;
		else if (space)
			n++, space = FALSE;
	}
	return n;
}

/* Structured data's text can carry tags and entities: plain text, one line. */
static char *plain(const char *s)
{
	if (!s)
		return NULL;
	GString *o = g_string_new(NULL);
	gboolean tag = FALSE;
	for (const char *p = s; *p; p++) {
		if (*p == '<') {
			tag = TRUE;
			continue;
		}
		if (tag) {
			if (*p == '>')
				tag = FALSE, g_string_append_c(o, ' ');
			continue;
		}
		if (*p == '&') {
			const char *semi = strchr(p, ';');
			if (semi && semi - p <= 8) {
				g_autofree char *ent = g_strndup(p + 1, semi - p - 1);
				gunichar u = 0;
				if (ent[0] == '#')
					u = ent[1] == 'x' || ent[1] == 'X' ? strtoul(ent + 2, NULL, 16) : strtoul(ent + 1, NULL, 10);
				else if (!strcmp(ent, "amp")) u = '&';
				else if (!strcmp(ent, "lt")) u = '<';
				else if (!strcmp(ent, "gt")) u = '>';
				else if (!strcmp(ent, "quot")) u = '"';
				else if (!strcmp(ent, "apos")) u = '\'';
				else if (!strcmp(ent, "nbsp")) u = ' ';
				if (u && g_unichar_validate(u)) {
					g_string_append_unichar(o, u);
					p = semi;
					continue;
				}
			}
		}
		g_string_append_c(o, g_ascii_isspace(*p) ? ' ' : *p);
	}
	char *t = g_strstrip(g_string_free(o, FALSE));
	/* runs of spaces to one */
	char *w = t;
	for (char *r = t; *r; r++)
		if (!(*r == ' ' && w > t && w[-1] == ' '))
			*w++ = *r;
	*w = 0;
	return t;
}

static void esc(GString *o, const char *s)
{
	g_autofree char *e = g_markup_escape_text(s ? s : "", -1);
	g_string_append(o, e);
}

/* ---- The quick look: does this page look like an article? ---- */

/* LIT (lower case) in [P, E), in either case: from one possible first byte to the next
 * (memchr, for each case of the first letter), as this runs over every page's HTML. */
static const char *find_ci(const char *p, const char *e, const char *lit)
{
	size_t n = strlen(lit);
	char lo = lit[0], up = g_ascii_toupper(lit[0]);
	const char *a = NULL, *b = NULL;
	while (p && p + n <= e) {
		if (!a || a < p)
			a = memchr(p, lo, e - p);
		if (up != lo && (!b || b < p))
			b = memchr(p, up, e - p);
		const char *c = !a ? b : !b ? a : MIN(a, b);
		if (!c || c + n > e)
			return NULL;
		if (!g_ascii_strncasecmp(c, lit, n))
			return c;
		p = c + 1;
	}
	return NULL;
}

static gboolean is_root(const char *uri)
{
	g_autoptr(GUri) u = uri ? g_uri_parse(uri, G_URI_FLAGS_NONE, NULL) : NULL;
	const char *path = u ? g_uri_get_path(u) : NULL;
	return !path || !*path || !strcmp(path, "/") || !g_ascii_strcasecmp(path, "/index.html");
}

gboolean reader_probably_article(const char *html, gsize len, const char *uri)
{
	const char *e = html + len, *p;
	gboolean typed = FALSE, recipe = FALSE, og = FALSE;
	/* What the page says it is: JSON-LD's "@type", Open Graph's og:type. */
	for (p = html; (p = find_ci(p, e, "application/ld+json"));) {
		const char *end = find_ci(p, e, "</script");
		if (!end)
			end = e;
		for (const char *t = p; (t = find_ci(t, end, "\"@type\"")); ) {
			t += 7;
			while (t < end && (g_ascii_isspace(*t) || *t == ':' || *t == '['))
				t++;
			if (t < end && *t == '"') {
				const char *q = memchr(t + 1, '"', end - t - 1);
				if (q) {
					g_autofree char *type = g_strndup(t + 1, q - t - 1);
					recipe |= is_recipe_type(type);
					typed |= is_article_type(type);
				}
			}
		}
		p = end;
	}
	gboolean website = FALSE;
	if ((p = find_ci(html, e, "og:type"))) {
		const char *near = p + 120 < e ? p + 120 : e;
		og = find_ci(p, near, "\"article\"") || find_ci(p, near, "'article'");
		website = find_ci(p, near, "\"website\"") != NULL;
	}
	/* How much it reads like prose: each paragraph of more than 140 characters counts
	 * the square root of how much more (Mozilla's measure for showing Reader), but only
	 * with its neighbours: paragraphs that follow one another closely, as an article's do,
	 * not a front page's summaries, each in its own box of pictures and links. */
	double score = 0, run = 0;
	const char *last_end = NULL;
	for (p = html; (p = find_ci(p, e, "<p")) && p + 3 < e;) {
		p += 2;
		if (*p != '>' && !g_ascii_isspace(*p))
			continue;
		const char *gt = memchr(p, '>', MIN(e - p, 600));
		if (!gt)
			continue;
		g_autofree char *attrs = g_ascii_strdown(p, gt - p);
		if (strstr(attrs, "comment") || strstr(attrs, "footer") || strstr(attrs, "sidebar") ||
		    strstr(attrs, "promo") || strstr(attrs, "newsletter") || strstr(attrs, "cookie") ||
		    strstr(attrs, "display:none") || strstr(attrs, "display: none") || strstr(attrs, " hidden"))
			continue;   /* (hidden: Reader won't show it either) */
		int n = 0;
		gboolean in_tag = FALSE, space = TRUE;
		const char *q = gt + 1, *limit = q + 20000 < e ? q + 20000 : e;
		for (; q < limit; q++) {
			if (*q == '<') {
				if (!g_ascii_strncasecmp(q, "</p", 3) || !g_ascii_strncasecmp(q, "<p>", 3) ||
				    !g_ascii_strncasecmp(q, "<p ", 3) || !g_ascii_strncasecmp(q, "</div", 5) ||
				    !g_ascii_strncasecmp(q, "</td", 4))
					break;
				in_tag = TRUE;
				continue;
			}
			if (in_tag) {
				in_tag = *q != '>';
				continue;
			}
			if (((unsigned char)*q & 0xC0) == 0x80)
				continue;
			if (g_ascii_isspace(*q)) {
				if (!space)
					n++;
				space = TRUE;
				continue;
			}
			space = FALSE;
			if (*q == '&') {   /* an entity: one character */
				const char *semi = memchr(q, ';', MIN(limit - q, 10));
				if (semi)
					q = semi;
			}
			n++;
		}
		if (n >= 30) {
			/* A run ends at a gap, or at a headline that's a link (a front page's next story). */
			gboolean linked_headline = FALSE;
			for (const char *h = last_end; h && (h = find_ci(h, p, "<h")) && !linked_headline; h += 2)
				if (h[2] >= '1' && h[2] <= '6') {
					const char *close = find_ci(h, p, "</h");
					linked_headline = close && find_ci(h, close, "href") != NULL;
				}
			if (!last_end || p - last_end > 2500 || linked_headline)
				run = 0;
			last_end = q;
		}
		if (n >= 140) {
			run += sqrt(n - 140);
			score = MAX(score, run);
		}
		p = q;
	}
	if (recipe)
		return TRUE;
	if (is_root(uri))
		return FALSE;   /* a front page, whatever its stories' paragraphs */
	if ((typed || og) && score > 8)
		return TRUE;
	return score > (website ? 40 : 20);
}

/* ---- The page, parsed ---- */

typedef struct {
	int text, links, commas, ps, imgs, lis, inputs, headings;
	double score;
	gboolean scored;
} Info;
#define INFO(n) ((Info *)(n)->_private)

static GRegex *re_unlikely, *re_maybe, *re_positive, *re_negative, *re_byline;

static gpointer compile_patterns(gpointer data)
{
	(void)data;
	xmlInitParser();   /* (once, before any thread parses: tabs may extract at once) */
	GRegexCompileFlags f = G_REGEX_CASELESS | G_REGEX_OPTIMIZE;
	re_unlikely = g_regex_new("-ad-|ai2html|banner|breadcrumbs|combx|comment|community|cover-wrap|disqus|"
		"extra|footer|gdpr|header|legends|menu|related|remark|replies|rss|shoutbox|sidebar|"
		"skyscraper|social|sponsor|supplemental|ad-break|agegate|pagination|pager|popup|"
		"yom-remote|newsletter|subscribe|promo|share|cookie|consent|paywall|navbox|navigation|"
		"outbrain|taboola|recommend|trending|most-?popular|most-?read|signup|sign-up|toolbar|"
		"mw-editsection|catlinks|noprint|mw-jump|hatnote|printfooter|ambox|tmbox|ombox|sistersitebox|"
		"links-block|tags-block|topic-list", f, 0, NULL);
	re_maybe = g_regex_new("and|article|body|column|content|main|shadow|story|prose", f, 0, NULL);
	re_positive = g_regex_new("article|body|content|entry|hentry|h-entry|main|page|pagination|post|"
		"text|blog|story|prose", f, 0, NULL);
	re_negative = g_regex_new("-ad-|hidden|^hid$| hid$| hid |^hid |banner|combx|comment|com-|contact|"
		"foot|footer|footnote|gdpr|masthead|media|meta|outbrain|promo|related|scroll|share|"
		"shoutbox|sidebar|skyscraper|sponsor|shopping|tags|tool|widget|newsletter|subscribe", f, 0, NULL);
	re_byline = g_regex_new("byline|author|dateline|writtenby|p-author", f, 0, NULL);
	return NULL;
}

static const char *tagname(xmlNode *n)
{
	return n && n->type == XML_ELEMENT_NODE ? (const char *)n->name : "";
}

static gboolean is(xmlNode *n, const char *t)
{
	return !strcmp(tagname(n), t);
}

static gboolean one_of(const char *t, const char *const *set)
{
	for (; *set; set++)
		if (!strcmp(t, *set))
			return TRUE;
	return FALSE;
}

/* An attribute's value, without copying it (NULL if absent). */
static const char *attr(xmlNode *n, const char *name)
{
	for (xmlAttr *a = n ? n->properties : NULL; a; a = a->next)
		if (!g_ascii_strcasecmp((const char *)a->name, name))
			return a->children && a->children->content ? (const char *)a->children->content : "";
	return NULL;
}

/* What a page calls an element: its class, id and (as BBC's pages have) its component. */
static char *class_and_id(xmlNode *n)
{
	const char *c = attr(n, "class"), *i = attr(n, "id"), *d = attr(n, "data-component");
	return g_strconcat(c ? c : "", " ", i ? i : "", d ? " " : "", d ? d : "", NULL);
}

static int class_weight(xmlNode *n)
{
	int w = 0;
	const char *both[] = {attr(n, "class"), attr(n, "id")};
	for (int k = 0; k < 2; k++) {
		if (!both[k] || !*both[k])
			continue;
		if (g_regex_match(re_negative, both[k], 0, NULL))
			w -= 25;
		if (g_regex_match(re_positive, both[k], 0, NULL))
			w += 25;
	}
	return w;
}

static void drop(xmlNode *n)
{
	xmlUnlinkNode(n);
	xmlFreeNode(n);
}

static const char *const DROP_TAGS[] = {
	"script", "style", "link", "meta", "template", "svg", "canvas", "iframe", "object", "embed",
	"form", "input", "button", "select", "textarea", "nav", "aside", "footer", "dialog", "video",
	"audio", "track", "map", "area", "frame", "frameset", "applet", "math", NULL };
static const char *const DROP_ROLES[] = {
	"navigation", "banner", "complementary", "contentinfo", "dialog", "alertdialog", "menu",
	"menubar", "search", "toolbar", NULL };

static gboolean hidden(xmlNode *n)
{
	const char *s = attr(n, "style"), *aria = attr(n, "aria-hidden"), *role = attr(n, "role");
	if (attr(n, "hidden") || (aria && !strcmp(aria, "true")) || (role && one_of(role, DROP_ROLES)))
		return TRUE;
	if (s) {
		g_autofree char *l = g_ascii_strdown(s, -1);
		g_strdelimit(l, " ", '\x01');
		GString *t = g_string_new(NULL);
		for (char *c = l; *c; c++)
			if (*c != '\x01')
				g_string_append_c(t, *c);
		gboolean h = strstr(t->str, "display:none") || strstr(t->str, "visibility:hidden");
		g_string_free(t, TRUE);
		return h;
	}
	return FALSE;
}

/* What can't be the article: scripts, forms, navigation, hidden things, and whatever's
 * named like a menu, a share bar or the comments. Text a page hides is left hidden (as
 * Firefox's Reader does: some sites hide the rest of an article until their scripts let
 * you read it); how much there was is counted, to say so. */
static void prune(xmlNode *n, gboolean in_table, int *hidden_text)
{
	for (xmlNode *c = n->children, *next; c; c = next) {
		next = c->next;
		if (c->type == XML_COMMENT_NODE || c->type == XML_PI_NODE) {
			drop(c);
			continue;
		}
		if (c->type != XML_ELEMENT_NODE)
			continue;
		const char *t = tagname(c);
		if (one_of(t, DROP_TAGS)) {
			drop(c);
			continue;
		}
		if (hidden(c)) {
			if (!strcmp(t, "p")) {
				g_autofree char *text = (char *)xmlNodeGetContent(c);
				*hidden_text += count_text(text, NULL);
			}
			drop(c);
			continue;
		}
		if (!in_table && strcmp(t, "body") && strcmp(t, "a") && strcmp(t, "article") && strcmp(t, "main")) {
			g_autofree char *ci = class_and_id(c);
			if (ci[0] != ' ' || ci[1]) {
				if (g_regex_match(re_unlikely, ci, 0, NULL) && !g_regex_match(re_maybe, ci, 0, NULL)) {
					drop(c);
					continue;
				}
				/* Who wrote it and when: printed above the article already. */
				if (g_regex_match(re_byline, ci, 0, NULL)) {
					g_autofree char *text = (char *)xmlNodeGetContent(c);
					if (count_text(text, NULL) < 150) {
						drop(c);
						continue;
					}
				}
			}
		}
		/* The page's own headline: Reader prints its title. */
		if (!strcmp(t, "h1")) {
			drop(c);
			continue;
		}
		prune(c, in_table || !strcmp(t, "table"), hidden_text);
	}
}

static Info *measure(xmlNode *n, GPtrArray *infos)
{
	Info *in = INFO(n);
	if (!in) {
		in = g_new0(Info, 1);
		n->_private = in;
		g_ptr_array_add(infos, in);
	}
	double score = in->score;
	gboolean scored = in->scored;
	memset(in, 0, sizeof *in);
	in->score = score;
	in->scored = scored;
	for (xmlNode *c = n->children; c; c = c->next) {
		if (c->type == XML_TEXT_NODE || c->type == XML_CDATA_SECTION_NODE) {
			in->text += count_text((const char *)c->content, &in->commas);
		} else if (c->type == XML_ELEMENT_NODE) {
			Info *ci = measure(c, infos);
			in->text += ci->text;
			in->links += ci->links;
			in->commas += ci->commas;
			in->ps += ci->ps;
			in->imgs += ci->imgs;
			in->lis += ci->lis;
			in->inputs += ci->inputs;
			in->headings += ci->headings;
		}
	}
	const char *t = tagname(n);
	if (!strcmp(t, "a"))
		in->links = in->text;
	else if (!strcmp(t, "p"))
		in->ps++;
	else if (!strcmp(t, "img"))
		in->imgs++;
	else if (!strcmp(t, "li"))
		in->lis++;
	else if (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2])
		in->headings += in->text;
	return in;
}

static double link_density(xmlNode *n)
{
	Info *in = INFO(n);
	return in && in->text ? (double)in->links / in->text : 0;
}

static const char *const BLOCKS[] = {
	"address", "article", "aside", "blockquote", "details", "dd", "div", "dl", "dt", "fieldset",
	"figcaption", "figure", "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "header", "hgroup",
	"hr", "li", "main", "nav", "ol", "p", "pre", "section", "table", "ul", NULL };

static gboolean has_block_child(xmlNode *n)
{
	for (xmlNode *c = n->children; c; c = c->next)
		if (c->type == XML_ELEMENT_NODE && one_of(tagname(c), BLOCKS))
			return TRUE;
	return FALSE;
}

static void init_score(xmlNode *n, GPtrArray *candidates)
{
	Info *in = INFO(n);
	if (in->scored)
		return;
	in->scored = TRUE;
	const char *t = tagname(n);
	static const char *const minus3[] = {"address", "ol", "ul", "dl", "dd", "dt", "li", "form", NULL};
	static const char *const minus5[] = {"h1", "h2", "h3", "h4", "h5", "h6", "th", NULL};
	static const char *const plus3[] = {"pre", "td", "blockquote", NULL};
	if (!strcmp(t, "div"))
		in->score += 5;
	else if (!strcmp(t, "article"))
		in->score += 10;
	else if (!strcmp(t, "main") || !strcmp(t, "section"))
		in->score += 3;
	else if (one_of(t, plus3))
		in->score += 3;
	else if (one_of(t, minus3))
		in->score -= 3;
	else if (one_of(t, minus5))
		in->score -= 5;
	const char *prop = attr(n, "itemprop");
	if (prop && strstr(prop, "articleBody"))
		in->score += 30;
	in->score += class_weight(n);
	g_ptr_array_add(candidates, n);
}

/* Each paragraph's worth goes to its parent (all), grandparent (half) and on up, less. */
static void score_paragraphs(xmlNode *n, xmlNode *body, GPtrArray *candidates)
{
	for (xmlNode *c = n->children; c; c = c->next) {
		if (c->type != XML_ELEMENT_NODE)
			continue;
		const char *t = tagname(c);
		gboolean para = !strcmp(t, "p") || !strcmp(t, "pre") || !strcmp(t, "td") ||
			((!strcmp(t, "div") || !strcmp(t, "section")) && !has_block_child(c));
		if (para) {
			Info *in = INFO(c);
			if (in->text >= 25) {
				double worth = 1 + in->commas + MIN(in->text / 100, 3);
				int level = 0;
				for (xmlNode *a = c->parent; a && a != body && a->type == XML_ELEMENT_NODE && level < 5; a = a->parent, level++) {
					init_score(a, candidates);
					INFO(a)->score += worth / (level == 0 ? 1 : level == 1 ? 2 : level * 3);
				}
			}
			if (strcmp(t, "div") && strcmp(t, "section"))
				continue;   /* (a text-only div may still hold more) */
		}
		score_paragraphs(c, body, candidates);
	}
}

static double final_score(xmlNode *n)
{
	return INFO(n)->score * (1 - link_density(n));
}

static gboolean is_ancestor(xmlNode *a, xmlNode *n)
{
	for (; n; n = n->parent)
		if (n == a)
			return TRUE;
	return FALSE;
}

static int cmp_final(gconstpointer a, gconstpointer b)
{
	double x = final_score(*(xmlNode **)a), y = final_score(*(xmlNode **)b);
	return x < y ? 1 : x > y ? -1 : 0;
}

static gboolean has_sentence_end(xmlNode *n)
{
	g_autofree char *t = (char *)xmlNodeGetContent(n);
	return t && (strstr(t, ". ") || g_str_has_suffix(g_strchomp(t), "."));
}

/* A table of data (kept) or one for layout (judged like any box)? */
static gboolean data_table(xmlNode *t)
{
	const char *role = attr(t, "role");
	if (role && !strcmp(role, "presentation"))
		return FALSE;
	int rows = 0, ths = 0, caption = 0;
	GQueue q = G_QUEUE_INIT;
	g_queue_push_tail(&q, t);
	while (!g_queue_is_empty(&q)) {
		xmlNode *n = g_queue_pop_head(&q);
		for (xmlNode *c = n->children; c; c = c->next) {
			if (c->type != XML_ELEMENT_NODE || is(c, "table"))
				continue;
			if (is(c, "tr"))
				rows++;
			else if (is(c, "th"))
				ths++;
			else if (is(c, "caption"))
				caption++;
			g_queue_push_tail(&q, c);
		}
	}
	return caption || ths || rows >= 10;
}

/* What's left in the article that looks like a box of links or pictures: dropped
 * (Readability's "clean conditionally"). */
static void clean(xmlNode *n, GPtrArray *infos)
{
	for (xmlNode *c = n->children, *next; c; c = next) {
		next = c->next;
		if (c->type != XML_ELEMENT_NODE)
			continue;
		clean(c, infos);
		const char *t = tagname(c);
		/* Footnote marks ([1], [2]) that lead to the bottom of the page. */
		if (!strcmp(t, "sup")) {
			xmlNode *a = c->children;
			while (a && a->type != XML_ELEMENT_NODE)
				a = a->next;
			const char *href = is(a, "a") ? attr(a, "href") : NULL;
			if (href && href[0] == '#') {
				drop(c);
				continue;
			}
		}
		static const char *const judged[] = {"div", "section", "table", "ul", "ol", "dl", "figure", "header", NULL};
		if (!one_of(t, judged))
			continue;
		if (!strcmp(t, "table") && data_table(c))
			continue;
		Info *in = measure(c, infos);
		int weight = class_weight(c);
		if (weight + (in->scored ? in->score : 0) < 0) {
			drop(c);
			continue;
		}
		if (in->commas >= 10)
			continue;
		gboolean list = !strcmp(t, "ul") || !strcmp(t, "ol") || !strcmp(t, "dl");
		double ld = link_density(c);
		int content = in->text;
		gboolean figure = !strcmp(t, "figure");
		if ((in->imgs > 1 && (double)in->ps / in->imgs < 0.5 && !figure) ||
		    (!list && in->lis - 100 > in->ps) ||
		    (in->inputs > in->ps / 3) ||
		    (!list && !figure && content < 25 && (in->imgs == 0 || in->imgs > 2)) ||
		    (!list && weight < 25 && ld > 0.2) ||
		    (weight >= 25 && ld > 0.5) ||
		    (list && ld > 0.5))
			drop(c);
	}
}

/* ---- Writing the article out: plain tags only ---- */

typedef struct {
	GString *out;
	const char *base;
	const char *title;
	char *last_img;
	gboolean title_seen;
	int words;
} Out;

static char *absolute(const char *base, const char *ref)
{
	if (!ref || !*ref)
		return NULL;
	g_autofree char *trimmed = g_strstrip(g_strdup(ref));
	xmlChar *u = xmlBuildURI((const xmlChar *)trimmed, (const xmlChar *)base);
	if (!u)
		return NULL;
	char *s = g_strdup((const char *)u);
	xmlFree(u);
	if (!g_str_has_prefix(s, "http://") && !g_str_has_prefix(s, "https://") && !g_str_has_prefix(s, "data:image/")
	    && s[0] != '#') {
		g_free(s);
		return NULL;   /* javascript: and the like */
	}
	return s;
}

/* From a srcset ("a.jpg 320w, b.jpg 800w"), the picture nearest 800 pixels wide, not over
 * about 1000: plenty for the column, and less for a G4 to fetch and decode. */
static char *pick_srcset(const char *srcset)
{
	if (!srcset || !*srcset)
		return NULL;
	g_auto(GStrv) parts = g_strsplit(srcset, ",", -1);
	char *best = NULL;
	int best_w = 0;
	gboolean best_ok = FALSE;
	for (int i = 0; parts[i]; i++) {
		g_auto(GStrv) f = g_strsplit_set(g_strstrip(parts[i]), " \t", -1);
		if (!f[0] || !*f[0])
			continue;
		int w = 0;
		for (int k = 1; f[k]; k++)
			if (g_str_has_suffix(f[k], "w"))
				w = atoi(f[k]);
			else if (g_str_has_suffix(f[k], "x"))
				w = (int)(atof(f[k]) * 700);
		if (!w)
			w = 700;
		gboolean ok = w <= 1000;
		if (!best || (ok && !best_ok) || (ok && w > best_w) || (!ok && !best_ok && w < best_w)) {
			g_free(best);
			best = g_strdup(f[0]);
			best_w = w;
			best_ok = ok;
		}
	}
	return best;
}

static gboolean placeholder(const char *src)
{
	return !src || !*src || g_str_has_prefix(src, "data:") || strstr(src, "placeholder") ||
		strstr(src, "blank.gif") || strstr(src, "spacer") || strstr(src, "1x1") || strstr(src, "lazy-load");
}

static char *image_source(xmlNode *img, const char *base)
{
	static const char *const lazy[] = {"data-src", "data-lazy-src", "data-original", "data-url", "data-hi-res-src",
					   "data-full-src", NULL};
	const char *src = attr(img, "src");
	g_autofree char *from_set = pick_srcset(attr(img, "data-srcset"));
	if (!from_set)
		from_set = pick_srcset(attr(img, "srcset"));
	if (!from_set && is(img->parent, "picture"))
		for (xmlNode *s = img->parent->children; s && !from_set; s = s->next)
			if (is(s, "source"))
				from_set = pick_srcset(attr(s, "srcset") ? attr(s, "srcset") : attr(s, "data-srcset"));
	const char *chosen = from_set;
	for (int i = 0; !chosen && lazy[i]; i++)
		if (attr(img, lazy[i]) && !placeholder(attr(img, lazy[i])))
			chosen = attr(img, lazy[i]);
	if (!chosen && !placeholder(src))
		chosen = src;
	return chosen ? absolute(base, chosen) : NULL;
}

static gboolean has_content(xmlNode *n)
{
	for (xmlNode *c = n->children; c; c = c->next) {
		if (c->type == XML_TEXT_NODE && c->content) {
			for (const char *p = (const char *)c->content; *p; p++)
				if (!g_ascii_isspace(*p))
					return TRUE;
		} else if (c->type == XML_ELEMENT_NODE) {
			if (is(c, "img") || is(c, "hr") || has_content(c))
				return TRUE;
		}
	}
	return FALSE;
}

static void emit(Out *o, xmlNode *n, gboolean pre);

static gboolean has_picture(xmlNode *n, const char *base)
{
	for (xmlNode *c = n->children; c; c = c->next) {
		if (c->type != XML_ELEMENT_NODE)
			continue;
		if (is(c, "img")) {
			g_autofree char *src = image_source(c, base);
			if (src)
				return TRUE;
		} else if (has_picture(c, base)) {
			return TRUE;
		}
	}
	return FALSE;
}

static void emit_children(Out *o, xmlNode *n, gboolean pre)
{
	for (xmlNode *c = n->children; c; c = c->next)
		emit(o, c, pre);
}

static void emit_text(Out *o, const char *s, gboolean pre)
{
	gboolean space = o->out->len && g_ascii_isspace(o->out->str[o->out->len - 1]);
	for (const char *p = s; *p; p++) {
		if (!pre && g_ascii_isspace(*p)) {
			if (!space)
				g_string_append_c(o->out, ' ');
			space = TRUE;
			continue;
		}
		if (space || p == s)
			o->words += !g_ascii_isspace(*p);
		space = FALSE;
		if (*p == '&') g_string_append(o->out, "&amp;");
		else if (*p == '<') g_string_append(o->out, "&lt;");
		else if (*p == '>') g_string_append(o->out, "&gt;");
		else g_string_append_c(o->out, *p);
	}
}

static const char *const KEEP[] = {
	"p", "br", "hr", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "li", "dl", "dt", "dd", "blockquote",
	"q", "pre", "code", "kbd", "samp", "em", "i", "strong", "b", "u", "s", "del", "ins", "mark", "small",
	"sub", "sup", "abbr", "cite", "time", "figure", "figcaption", "table", "thead", "tbody", "tfoot",
	"tr", "th", "td", "caption", NULL };
static const char *const AS_DIV[] = {"div", "section", "article", "main", "header", "hgroup", "details",
				     "summary", "center", NULL};

static void emit(Out *o, xmlNode *n, gboolean pre)
{
	if (n->type == XML_TEXT_NODE || n->type == XML_CDATA_SECTION_NODE) {
		if (n->content)
			emit_text(o, (const char *)n->content, pre);
		return;
	}
	if (n->type != XML_ELEMENT_NODE)
		return;
	const char *t = tagname(n);
	if (!strcmp(t, "img")) {
		const char *w = attr(n, "width"), *h = attr(n, "height");
		if ((w && atoi(w) > 0 && atoi(w) <= 2) || (h && atoi(h) > 0 && atoi(h) <= 2))
			return;   /* a tracking pixel */
		g_autofree char *src = image_source(n, o->base);
		if (!src || (o->last_img && !strcmp(src, o->last_img)))
			return;
		g_free(o->last_img);
		o->last_img = g_strdup(src);
		g_string_append(o->out, "<img src=\"");
		esc(o->out, src);
		g_string_append(o->out, "\" alt=\"");
		esc(o->out, attr(n, "alt"));
		g_string_append(o->out, "\"");
		if (w && atoi(w) > 0 && h && atoi(h) > 0)
			g_string_append_printf(o->out, " width=\"%d\" height=\"%d\"", atoi(w), atoi(h));
		g_string_append(o->out, " loading=\"lazy\" decoding=\"async\">");
		return;
	}
	if (!strcmp(t, "br") || !strcmp(t, "hr")) {
		g_string_append_printf(o->out, "<%s>", t);
		return;
	}
	gboolean heading = (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2]);
	if (heading && !o->title_seen && o->title) {
		/* The article's own title, printed already above it. */
		g_autofree char *text = (char *)xmlNodeGetContent(n);
		g_autofree char *a = plain(text), *b = plain(o->title);
		if (a && b && !g_ascii_strcasecmp(a, b)) {
			o->title_seen = TRUE;
			return;
		}
	}
	if (!strcmp(t, "a")) {
		g_autofree char *href = absolute(o->base, attr(n, "href"));
		if (!href || href[0] == '#') {
			emit_children(o, n, pre);
			return;
		}
		g_string_append(o->out, "<a href=\"");
		esc(o->out, href);
		g_string_append(o->out, "\">");
		emit_children(o, n, pre);
		g_string_append(o->out, "</a>");
		return;
	}
	const char *out_tag = !strcmp(t, "h1") ? "h2" : one_of(t, KEEP) ? t : one_of(t, AS_DIV) ? "div" : NULL;
	if (!out_tag) {   /* span, font, picture, noscript, a site's own elements: their insides */
		emit_children(o, n, pre);
		return;
	}
	static const char *const may_be_empty[] = {"td", "th", "tr", NULL};
	if (!one_of(out_tag, may_be_empty) && !has_content(n))
		return;
	if (!strcmp(t, "figure") && !has_picture(n, o->base))
		return;   /* a video's caption, the video gone */
	g_string_append_printf(o->out, "<%s", out_tag);
	static const char *const keep_attrs[] = {"colspan", "rowspan", "datetime", "start", "title", NULL};
	for (int i = 0; keep_attrs[i]; i++) {
		const char *v = attr(n, keep_attrs[i]);
		if (v && (strcmp(keep_attrs[i], "title") || !strcmp(t, "abbr"))) {
			g_string_append_printf(o->out, " %s=\"", keep_attrs[i]);
			esc(o->out, v);
			g_string_append_c(o->out, '"');
		}
	}
	g_string_append_c(o->out, '>');
	emit_children(o, n, pre || !strcmp(t, "pre"));
	g_string_append_printf(o->out, "</%s>", out_tag);
}

/* ---- A recipe, from its structured data ---- */

static char *duration(const char *iso)
{
	/* "PT1H30M", "P0DT0H20M" */
	if (!iso || iso[0] != 'P')
		return NULL;
	const char *t = strchr(iso, 'T');
	if (!t)
		return NULL;
	int h = 0, m = 0;
	const char *H = strchr(t, 'H'), *M = strchr(t, 'M');
	if (H)
		h = atoi(t + 1);
	if (M)
		m = atoi(H ? H + 1 : t + 1);
	h += m / 60;
	m %= 60;
	if (!h && !m)
		return NULL;
	return h && m ? g_strdup_printf("%d hr %d min", h, m) : h ? g_strdup_printf("%d hr", h) : g_strdup_printf("%d min", m);
}

static void recipe_steps(GString *o, J *j, int *words)
{
	if (!j)
		return;
	if (j->t == J_STR) {
		g_auto(GStrv) lines = g_strsplit(j->s, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			g_autofree char *s = plain(lines[i]);
			if (s && *s) {
				g_string_append(o, "<li>");
				esc(o, s);
				g_string_append(o, "</li>");
				*words += count_words(s);
			}
		}
		return;
	}
	if (j->t == J_ARR) {
		for (guint i = 0; i < j->v->len; i++)
			recipe_steps(o, j->v->pdata[i], words);
		return;
	}
	if (j->t != J_OBJ)
		return;
	J *items = j_get(j, "itemListElement");
	if (items) {   /* a HowToSection: its name, then its steps */
		g_autofree char *name = plain(j_text(j_get(j, "name")));
		if (name && *name) {
			g_string_append(o, "<li class=\"section\">");
			esc(o, name);
			g_string_append(o, "</li>");
		}
		recipe_steps(o, items, words);
		return;
	}
	J *text = j_get(j, "text");
	recipe_steps(o, text ? text : j_get(j, "name"), words);
}

static char *recipe_body(J *r, ReaderArticle *a)
{
	GString *o = g_string_new(NULL);
	g_autofree char *desc = plain(j_text(j_get(r, "description")));
	if (desc && *desc) {
		g_string_append(o, "<p class=\"standfirst\">");
		esc(o, desc);
		g_string_append(o, "</p>");
	}
	GString *facts = g_string_new(NULL);
	struct { const char *key, *label; } times[] = {{"prepTime", "Prep"}, {"cookTime", "Cook"}, {"totalTime", "Total"}};
	for (int i = 0; i < 3; i++) {
		g_autofree char *d = duration(j_text(j_get(r, times[i].key)));
		if (d)
			g_string_append_printf(facts, "%s%s %s", facts->len ? " · " : "", times[i].label, d);
	}
	/* recipeYield: "4", "4 servings", or a list of both: the one in words, if there is one. */
	J *yield = j_get(r, "recipeYield");
	const char *y = j_text(yield);
	if (yield && yield->t == J_ARR)
		for (guint i = 0; i < yield->v->len; i++) {
			const char *v = j_text(yield->v->pdata[i]);
			for (const char *c = v; c && *c; c++)
				if (g_ascii_isalpha(*c)) {
					y = v;
					i = yield->v->len;
					break;
				}
		}
	if (y)
		g_string_append_printf(facts, "%sMakes %s", facts->len ? " · " : "", y);
	if (facts->len) {
		g_string_append(o, "<p class=\"facts\">");
		esc(o, facts->str);
		g_string_append(o, "</p>");
	}
	g_string_free(facts, TRUE);
	J *ing = j_get(r, "recipeIngredient");
	if (!ing)
		ing = j_get(r, "ingredients");
	if (ing && ing->t == J_ARR && ing->v->len) {
		g_string_append(o, "<h2>Ingredients</h2><ul class=\"ingredients\">");
		for (guint i = 0; i < ing->v->len; i++) {
			g_autofree char *s = plain(j_text(ing->v->pdata[i]));
			if (s && *s) {
				g_string_append(o, "<li>");
				esc(o, s);
				g_string_append(o, "</li>");
				a->words += count_words(s);
			}
		}
		g_string_append(o, "</ul>");
	}
	J *steps = j_get(r, "recipeInstructions");
	if (steps) {
		g_string_append(o, "<h2>Method</h2><ol class=\"method\">");
		recipe_steps(o, steps, &a->words);
		g_string_append(o, "</ol>");
	}
	if (!ing && !steps) {
		g_string_free(o, TRUE);
		return NULL;
	}
	return g_string_free(o, FALSE);
}

/* ---- The article ---- */

static const char *meta(xmlNode *head, const char *const *names)
{
	for (int i = 0; names[i]; i++)
		for (xmlNode *m = head ? head->children : NULL; m; m = m->next) {
			if (!is(m, "meta"))
				continue;
			const char *k = attr(m, "property");
			if (!k)
				k = attr(m, "name");
			if (!k)
				k = attr(m, "itemprop");
			const char *v = attr(m, "content");
			if (k && v && *v && !g_ascii_strcasecmp(k, names[i]))
				return v;
		}
	return NULL;
}

static xmlNode *find_tag(xmlNode *n, const char *t)
{
	for (xmlNode *c = n ? n->children : NULL; c; c = c->next) {
		if (is(c, t))
			return c;
		xmlNode *f = find_tag(c, t);
		if (f)
			return f;
	}
	return NULL;
}

/* A short element saying who wrote it (looked for before the page is pruned). */
static char *find_byline(xmlNode *n, int depth)
{
	for (xmlNode *c = n ? n->children : NULL; c && depth < 40; c = c->next) {
		if (c->type != XML_ELEMENT_NODE || one_of(tagname(c), DROP_TAGS))
			continue;
		const char *rel = attr(c, "rel"), *prop = attr(c, "itemprop");
		g_autofree char *ci = class_and_id(c);
		if ((rel && !strcmp(rel, "author")) || (prop && strstr(prop, "author")) ||
		    g_regex_match(re_byline, ci, 0, NULL)) {
			g_autofree char *raw = (char *)xmlNodeGetContent(c);
			char *t = plain(raw);
			int n2 = t ? count_text(t, NULL) : 0;
			if (n2 > 2 && n2 < 100)
				return t;
			g_free(t);
		}
		char *f = find_byline(c, depth + 1);
		if (f)
			return f;
	}
	return NULL;
}

static char *authors(J *a)
{
	if (!a)
		return NULL;
	if (a->t != J_ARR)
		return plain(j_text(a));
	GString *s = g_string_new(NULL);
	for (guint i = 0; i < a->v->len && i < 4; i++) {
		g_autofree char *n = plain(j_text(a->v->pdata[i]));
		if (n && *n && !g_str_has_prefix(n, "http"))
			g_string_append_printf(s, "%s%s", s->len ? (i + 1 == a->v->len ? " and " : ", ") : "", n);
	}
	return g_string_free(s, !s->len);
}

/* " | Site", " - Site": off a title, when what's after is the site's name or the shorter
 * part (SUFFIX: what was taken off). */
static char *tidy_title(const char *t, const char *site, char **suffix)
{
	char *s = plain(t);
	if (!s)
		return NULL;
	static const char *const seps[] = {" | ", " – ", " — ", " - ", " :: ", NULL};
	for (int i = 0; seps[i]; i++) {
		char *at = g_strrstr(s, seps[i]);
		if (!at)
			continue;
		const char *after = at + strlen(seps[i]);
		if ((site && !g_ascii_strcasecmp(after, site)) || count_text(after, NULL) < count_text(s, NULL) / 2) {
			if (suffix)
				*suffix = g_strdup(after);
			*at = 0;
			break;
		}
	}
	return s;
}

static char *host_of(const char *uri)
{
	g_autoptr(GUri) u = uri ? g_uri_parse(uri, G_URI_FLAGS_NONE, NULL) : NULL;
	const char *h = u ? g_uri_get_host(u) : NULL;
	if (!h)
		return NULL;
	return g_strdup(g_str_has_prefix(h, "www.") ? h + 4 : h);
}

ReaderArticle *reader_extract(const char *html, gsize len, const char *uri)
{
	static GOnce once = G_ONCE_INIT;
	g_once(&once, compile_patterns, NULL);
	gint64 t0 = g_get_monotonic_time();
	ReaderArticle *a = g_new0(ReaderArticle, 1);
	a->method = "none";
	htmlDocPtr doc = htmlReadMemory(html, (int)MIN(len, (gsize)G_MAXINT), uri, NULL,
		HTML_PARSE_RECOVER | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING | HTML_PARSE_NONET | HTML_PARSE_COMPACT);
	if (!doc) {
		a->ms = (g_get_monotonic_time() - t0) / 1000.0;
		return a;
	}
	xmlNode *root = xmlDocGetRootElement(doc);
	xmlNode *head = find_tag(root, "head"), *body = find_tag(root, "body");
	const char *base_href = NULL;
	for (xmlNode *b = head ? head->children : NULL; b; b = b->next)
		if (is(b, "base") && attr(b, "href"))
			base_href = attr(b, "href");
	g_autofree char *base = base_href ? absolute(uri, base_href) : NULL;
	const char *baseuri = base ? base : uri;

	/* Structured data: a recipe, an article's title, authors, date and text. */
	J *recipe = NULL, *article = NULL;
	GPtrArray *data = g_ptr_array_new_with_free_func((GDestroyNotify)j_free);
	GQueue q = G_QUEUE_INIT;
	g_queue_push_tail(&q, root);
	while (!g_queue_is_empty(&q)) {
		xmlNode *n = g_queue_pop_head(&q);
		for (xmlNode *c = n ? n->children : NULL; c; c = c->next) {
			if (c->type != XML_ELEMENT_NODE)
				continue;
			const char *type = attr(c, "type");
			if (is(c, "script") && type && strstr(type, "ld+json")) {
				g_autofree char *text = (char *)xmlNodeGetContent(c);
				const char *p = text;
				J *j = text ? j_value(&p, text + strlen(text), 0) : NULL;
				if (j) {
					g_ptr_array_add(data, j);
					if (!recipe)
						recipe = j_find(j, is_recipe_type, 0);
					if (!article)
						article = j_find(j, is_article_type, 0);
				}
			} else {
				g_queue_push_tail(&q, c);
			}
		}
	}
	J *info = recipe ? recipe : article;
	static const char *const site_names[] = {"og:site_name", "application-name", NULL};
	static const char *const titles[] = {"og:title", "twitter:title", NULL};
	static const char *const author_names[] = {"author", "article:author", "byl", "sailthru.author", NULL};
	static const char *const dates[] = {"article:published_time", "datePublished", "pubdate", "date", NULL};
	static const char *const images[] = {"og:image", "twitter:image", NULL};
	/* The site's name: its own, or what follows its title's " - ", or the publisher's. */
	xmlNode *title_el = find_tag(head, "title");
	g_autofree char *page_title = title_el ? (char *)xmlNodeGetContent(title_el) : NULL;
	g_autofree char *suffix = NULL;
	g_autofree char *tidied = tidy_title(page_title, NULL, &suffix);
	const char *site = meta(head, site_names);
	a->site = site ? plain(site) : suffix && count_text(suffix, NULL) <= 30 ? g_strdup(suffix) : NULL;
	if (!a->site && info)
		a->site = plain(j_text(j_get(j_get(info, "publisher"), "name")));
	if (!a->site)
		a->site = host_of(uri);
	/* The title: the page's own for sharing (it's what the site calls the article), then
	 * the structured data's, then the page's title without the site's name. */
	const char *og_title = meta(head, titles);
	if (recipe)
		a->title = plain(j_text(j_get(recipe, "name")));
	if (!a->title && og_title)
		a->title = tidy_title(og_title, a->site, NULL);
	if (!a->title && info)
		a->title = plain(j_text(j_get(info, "headline")));
	if (!a->title)
		a->title = g_strdup(tidied);
	a->byline = info ? authors(j_get(info, "author")) : NULL;
	if (!a->byline) {
		const char *m = meta(head, author_names);
		if (m && !g_str_has_prefix(m, "http"))
			a->byline = plain(m);
	}
	if (!a->byline && body)
		a->byline = find_byline(body, 0);
	if (a->byline && !g_ascii_strncasecmp(a->byline, "by ", 3))
		memmove(a->byline, a->byline + 3, strlen(a->byline + 3) + 1);
	const char *date = info ? j_text(j_get(info, "datePublished")) : NULL;
	a->date = g_strdup(date ? date : meta(head, dates));
	J *img = info ? j_get(info, "image") : NULL;
	const char *im = img ? j_text(img) : NULL;
	if (img && img->t == J_OBJ && j_text(j_get(img, "url")))
		im = j_text(j_get(img, "url"));
	if (!im)
		im = meta(head, images);
	a->image = im ? absolute(baseuri, im) : NULL;

	if (recipe) {
		a->body = recipe_body(recipe, a);
		if (a->body)
			a->method = "recipe";
	}

	/* The page itself. */
	if (!a->body && body) {
		GPtrArray *infos = g_ptr_array_new_with_free_func(g_free);
		GPtrArray *candidates = g_ptr_array_new();
		int hidden_text = 0;
		prune(body, FALSE, &hidden_text);
		a->partial = hidden_text >= 400;
		measure(body, infos);
		score_paragraphs(body, body, candidates);
		xmlNode *top = NULL;
		if (candidates->len) {
			g_ptr_array_sort(candidates, cmp_final);
			top = candidates->pdata[0];
			double best = final_score(top);
			/* Most of the best few inside one box (an article cut up by adverts): that box. */
			for (xmlNode *up = top->parent; up && up != body; up = up->parent) {
				int inside = 0;
				for (guint i = 1; i < MIN(candidates->len, 5); i++) {
					xmlNode *c = candidates->pdata[i];
					if (final_score(c) >= best * 0.75 && is_ancestor(up, c))
						inside++;
				}
				if (inside >= 3) {
					top = up;
					if (!INFO(top)->scored)
						init_score(top, candidates);
					break;
				}
			}
			/* An only child: its parent, which may carry the headline and pictures too. */
			while (top->parent && top->parent != body && top->parent->type == XML_ELEMENT_NODE) {
				int kids = 0;
				for (xmlNode *c = top->parent->children; c; c = c->next)
					kids += c->type == XML_ELEMENT_NODE;
				if (kids != 1)
					break;
				top = top->parent;
			}
		}
		if (top && INFO(top)->text >= 200) {
			/* The best box, and its siblings that are part of it. */
			double best = final_score(top);
			double threshold = MAX(10, best * 0.2);
			GPtrArray *parts = g_ptr_array_new();
			const char *top_class = attr(top, "class");
			for (xmlNode *s = top->parent ? top->parent->children : top; s; s = s->next) {
				if (s->type != XML_ELEMENT_NODE)
					continue;
				gboolean take = s == top;
				if (!take && INFO(s)) {
					double bonus = top_class && *top_class && attr(s, "class") && !strcmp(attr(s, "class"), top_class) ? best * 0.2 : 0;
					if (INFO(s)->scored && final_score(s) + bonus >= threshold)
						take = TRUE;
					else if (is(s, "p")) {
						double ld = link_density(s);
						int n = INFO(s)->text;
						take = (n > 80 && ld < 0.25) || (n > 0 && n <= 80 && ld == 0 && has_sentence_end(s));
					}
				}
				if (take)
					g_ptr_array_add(parts, s);
				if (!top->parent)
					break;
			}
			Out o = {g_string_new(NULL), baseuri, a->title, NULL, FALSE, 0};
			for (guint i = 0; i < parts->len; i++) {
				/* Each part in a box of its own, so that cleaning can judge the part too. */
				xmlNode *wrap = xmlNewNode(NULL, (const xmlChar *)"div"), *part = parts->pdata[i];
				xmlUnlinkNode(part);
				xmlAddChild(wrap, part);
				measure(wrap, infos);
				clean(wrap, infos);
				for (xmlNode *c = wrap->children; c; c = c->next)
					emit(&o, c, FALSE);
				xmlFreeNode(wrap);
			}
			g_free(o.last_img);
			a->words = o.words;
			if (o.words >= 60) {
				a->body = g_string_free(o.out, FALSE);
				a->method = "scored";
			} else {
				g_string_free(o.out, TRUE);
			}
			g_ptr_array_free(parts, TRUE);
		}
		g_ptr_array_free(candidates, TRUE);
		/* (each node's _private points into infos: cleared before the document goes) */
		GQueue all = G_QUEUE_INIT;
		g_queue_push_tail(&all, root);
		while (!g_queue_is_empty(&all)) {
			xmlNode *n = g_queue_pop_head(&all);
			n->_private = NULL;
			for (xmlNode *c = n->children; c; c = c->next)
				if (c->type == XML_ELEMENT_NODE)
					g_queue_push_tail(&all, c);
		}
		g_ptr_array_free(infos, TRUE);
	}

	/* Too little on the page (one drawn by its scripts): the text in its structured data. */
	const char *ab = article ? j_text(j_get(article, "articleBody")) : NULL;
	if (ab && strlen(ab) > 600 && (!a->body || a->words < 150)) {
		GString *o = g_string_new(NULL);
		g_auto(GStrv) paras = g_strsplit(ab, "\n", -1);
		int words = 0;
		for (int i = 0; paras[i]; i++) {
			g_autofree char *p = plain(paras[i]);
			if (!p || !*p)
				continue;
			g_string_append(o, "<p>");
			esc(o, p);
			g_string_append(o, "</p>");
			for (char *c = p; *c; c++)
				words += *c == ' ';
			words++;
		}
		if (words > a->words) {
			g_free(a->body);
			a->body = g_string_free(o, FALSE);
			a->words = words;
			a->method = "article-body";
		} else {
			g_string_free(o, TRUE);
		}
	}
	g_ptr_array_free(data, TRUE);
	xmlFreeDoc(doc);
	a->ms = (g_get_monotonic_time() - t0) / 1000.0;
	return a;
}

void reader_article_free(ReaderArticle *a)
{
	if (!a)
		return;
	g_free(a->title);
	g_free(a->byline);
	g_free(a->site);
	g_free(a->date);
	g_free(a->image);
	g_free(a->body);
	g_free(a);
}

/* ---- The page shown ---- */

static const char STYLE[] =
	":root{--bg:#fbfbfa;--fg:#1d1d1f;--muted:#6e6e73;--link:#0a64d2;--rule:#d8d8dc;--tint:#f0f0f2}"
	"html.dark{--bg:#1e1e1f;--fg:#e8e8ea;--muted:#a1a1a8;--link:#5ea8ff;--rule:#3a3a3e;--tint:#2a2a2d}"
	"html{background:var(--bg);color:var(--fg)}"
	"body{margin:0;padding:2.2em 1.6em 3em;font:17px/1.6 Inter,'DejaVu Sans',sans-serif;"
	"-webkit-font-smoothing:antialiased;overflow-wrap:break-word}"
	"main,footer{max-width:34em;margin:0 auto}"
	".site{margin:0;color:var(--muted);font-size:.72em;font-weight:600;letter-spacing:.08em;text-transform:uppercase}"
	"h1{font-size:1.85em;line-height:1.18;font-weight:700;letter-spacing:-.01em;margin:.25em 0 .35em}"
	".byline{margin:0 0 1.6em;color:var(--muted);font-size:.88em}"
	"h2{font-size:1.3em;line-height:1.3;margin:1.6em 0 .5em}h3,h4,h5,h6{font-size:1.08em;margin:1.4em 0 .4em}"
	"p{margin:0 0 1em}a{color:var(--link);text-decoration:none}a:hover{text-decoration:underline}"
	"img{display:block;max-width:100%;height:auto;margin:1.2em auto;border-radius:6px}"
	"figure{margin:1.6em 0}figcaption{color:var(--muted);font-size:.82em;line-height:1.45;margin-top:-.6em}"
	"blockquote{margin:1.2em 0;padding:.1em 0 .1em 1.1em;border-left:3px solid var(--rule);color:var(--muted)}"
	"pre,code{font:14px/1.45 'DejaVu Sans Mono',monospace}pre{overflow:auto;background:var(--tint);padding:.8em;border-radius:6px}"
	"table{display:block;max-width:100%;overflow-x:auto;border-collapse:collapse;font-size:.82em;margin:1.2em 0}"
	"td,th{border:1px solid var(--rule);padding:.3em .55em;vertical-align:top}th{background:var(--tint)}"
	"hr{border:0;border-top:1px solid var(--rule);margin:2em 0}"
	".standfirst{font-size:1.1em;color:var(--muted)}.facts{font-size:.9em;color:var(--muted)}"
	"ul.ingredients li{margin:.25em 0}ol.method li{margin:.6em 0}li.section{list-style:none;font-weight:600;margin-top:1.2em}"
	".partial{margin-top:2em;padding:.8em 1em;background:var(--tint);border-radius:6px;color:var(--muted);font-size:.9em}"
	"footer{margin-top:3em;padding-top:1em;border-top:1px solid var(--rule);color:var(--muted);font-size:.8em}";

static char *nice_date(const char *iso)
{
	if (!iso)
		return NULL;
	g_autoptr(GTimeZone) local = g_time_zone_new_local();
	g_autoptr(GDateTime) d = g_date_time_new_from_iso8601(iso, local);
	if (!d && strlen(iso) == 10) {
		g_autofree char *full = g_strconcat(iso, "T12:00:00", NULL);
		d = g_date_time_new_from_iso8601(full, local);
	}
	if (!d)
		return NULL;
	g_autoptr(GDateTime) here = g_date_time_to_local(d);
	return g_date_time_format(here, "%-d %B %Y");
}

char *reader_page(const ReaderArticle *a, const char *uri, gboolean dark)
{
	GString *o = g_string_new(NULL);
	g_string_append_printf(o, "<!DOCTYPE html><html class=\"%s\"><head><meta charset=\"utf-8\">"
		"<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; img-src http: https: data:; "
		"style-src 'unsafe-inline'; font-src 'none'\"><meta name=\"color-scheme\" content=\"%s\">"
		"<meta name=\"referrer\" content=\"no-referrer\"><title>", dark ? "dark" : "light", dark ? "dark" : "light");
	esc(o, a && a->title ? a->title : "Reader");
	g_string_append_printf(o, "</title><style>%s</style></head><body><main>", STYLE);
	if (a && a->site) {
		g_string_append(o, "<p class=\"site\">");
		esc(o, a->site);
		g_string_append(o, "</p>");
	}
	if (a && a->title) {
		g_string_append(o, "<h1>");
		esc(o, a->title);
		g_string_append(o, "</h1>");
	}
	g_autofree char *when = a ? nice_date(a->date) : NULL;
	if (a && (a->byline || when)) {
		g_string_append(o, "<p class=\"byline\">");
		esc(o, a->byline);
		if (a->byline && when)
			g_string_append(o, " · ");
		esc(o, when);
		g_string_append(o, "</p>");
	}
	if (a && a->body) {
		if (a->image && !strstr(a->body, "<img")) {
			g_string_append(o, "<img src=\"");
			esc(o, a->image);
			g_string_append(o, "\" alt=\"\" decoding=\"async\">");
		}
		g_string_append(o, a->body);
	} else {
		g_string_append(o, "<p>Reader couldn't find an article on this page.</p>");
	}
	if (a && a->body && a->partial)
		g_string_append(o, "<p class=\"partial\">This site shows the rest of the article only on its own page.</p>");
	g_string_append(o, "</main><footer><a href=\"");
	esc(o, uri);
	g_string_append(o, "\">The original page</a>");
	if (a && a->body) {
		int minutes = MAX(1, (a->words + 120) / 240);
		g_string_append_printf(o, " · about %d minute%s reading", minutes, minutes == 1 ? "'s" : "s'");
	}
	g_string_append(o, "</footer></body></html>");
	return g_string_free(o, FALSE);
}
