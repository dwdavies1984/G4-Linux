/* SPDX-License-Identifier: GPL-2.0-or-later */
/* An EPUB, read: a zip (libarchive) holding META-INF/container.xml, which names the
 * package (OPF): its metadata (title, author, identifier, cover), its manifest (every
 * file, by id), its spine (the chapters in order), and its table of contents (EPUB 3's
 * nav document, or EPUB 2's NCX). Text files are read in one pass, into memory (a long
 * novel's are about a megabyte); pictures only when a page shows them. */
#include "books.h"
#include <archive.h>
#include <archive_entry.h>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <string.h>

/* ---- The zip ---- */

static struct archive *zip_open(const char *path)
{
	struct archive *a = archive_read_new();
	archive_read_support_format_zip(a);
	if (archive_read_open_filename(a, path, 64 * 1024) != ARCHIVE_OK) {
		archive_read_free(a);
		return NULL;
	}
	return a;
}

static GBytes *read_entry(struct archive *a, struct archive_entry *e)
{
	la_int64_t size = archive_entry_size(e);
	if (size < 0 || size > 64 * 1024 * 1024)
		size = 0;
	GByteArray *buf = g_byte_array_sized_new(size ? (guint)size : 4096);
	char tmp[16384];
	la_ssize_t n;
	while ((n = archive_read_data(a, tmp, sizeof tmp)) > 0)
		g_byte_array_append(buf, (guint8 *)tmp, (guint)n);
	return g_byte_array_free_to_bytes(buf);
}

static gboolean is_text(const char *name)
{
	const char *dot = strrchr(name, '.');
	if (!dot)
		return FALSE;
	static const char *const ext[] = {".xhtml", ".html", ".htm", ".xml", ".opf", ".ncx", ".css", NULL};
	for (int i = 0; ext[i]; i++)
		if (!g_ascii_strcasecmp(dot, ext[i]))
			return TRUE;
	return FALSE;
}

static gboolean is_picture(const char *name)
{
	const char *dot = strrchr(name, '.');
	static const char *const ext[] = {".jpg", ".jpeg", ".png", ".gif", ".svg", ".webp", NULL};
	for (int i = 0; dot && ext[i]; i++)
		if (!g_ascii_strcasecmp(dot, ext[i]))
			return TRUE;
	return FALSE;
}

static void on_header_size(GdkPixbufLoader *l, int w, int h, gpointer p)
{
	(void)l;
	*(guint *)p = ((guint)MIN(w, 65535) << 16) | (guint)MIN(h, 65535);
}

static guint pack(guint w, guint h)
{
	return w && h ? (MIN(w, 65535) << 16) | MIN(h, 65535) : 0;
}

/* JPEG, PNG and GIF sizes read straight from their headers (no decoder started). */
static guint header_size(const guchar *d, gsize n)
{
	if (n >= 24 && !memcmp(d, "\x89PNG", 4))
		return pack((guint)d[16] << 24 | (guint)d[17] << 16 | (guint)d[18] << 8 | d[19], (guint)d[20] << 24 | (guint)d[21] << 16 | (guint)d[22] << 8 | d[23]);
	if (n >= 10 && (!memcmp(d, "GIF87a", 6) || !memcmp(d, "GIF89a", 6)))
		return pack(d[6] | (guint)d[7] << 8, d[8] | (guint)d[9] << 8);
	if (n >= 4 && d[0] == 0xff && d[1] == 0xd8) {
		gsize i = 2;
		while (i + 9 < n) {
			if (d[i] != 0xff) {
				i++;
				continue;
			}
			guchar m = d[i + 1];
			if (m == 0xff) {
				i++;
				continue;
			}
			gsize len = (gsize)d[i + 2] << 8 | d[i + 3];
			/* A frame's header (SOF0 to SOF15, but not DHT, JPG or DAC): its height, then width */
			if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc)
				return pack((guint)d[i + 7] << 8 | d[i + 8], (guint)d[i + 5] << 8 | d[i + 6]);
			if (m == 0xd8 || (m >= 0xd0 && m <= 0xd7) || m == 0x01) {
				i += 2;
				continue;
			}
			i += 2 + len;
		}
	}
	return 0;
}

/* A picture's size, from the start of its file (its header): no more is decoded. */
static guint picture_size(struct archive *a)
{
	guchar head[65536];
	gsize got = 0;
	la_ssize_t n;
	while (got < sizeof head && (n = archive_read_data(a, head + got, MIN(sizeof head - got, 16384))) > 0) {
		got += (gsize)n;
		guint quick = header_size(head, got);
		if (quick)
			return quick;
	}
	/* Something else (SVG, WebP…): as gdk-pixbuf reads it */
	GdkPixbufLoader *l = gdk_pixbuf_loader_new();
	guint size = 0;
	g_signal_connect(l, "size-prepared", G_CALLBACK(on_header_size), &size);
	gdk_pixbuf_loader_write(l, head, got, NULL);
	gdk_pixbuf_loader_close(l, NULL);
	g_object_unref(l);
	return size;
}

/* The text files, in one pass: all of them (whole), or only the container and the
 * package (the library's quick look). Pictures: their sizes only. */
static GHashTable *read_texts(const char *path, gboolean whole, GHashTable *pictures, GError **error)
{
	struct archive *a = zip_open(path);
	if (!a) {
		g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "“%s” isn’t a book that can be opened.", path);
		return NULL;
	}
	GHashTable *t = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_bytes_unref);
	struct archive_entry *e;
	gboolean container = FALSE, opf = FALSE;
	while (archive_read_next_header(a, &e) == ARCHIVE_OK) {
		const char *name = archive_entry_pathname(e);
		if (!name)
			continue;
		gboolean want = whole ? is_text(name) : (!strcmp(name, "META-INF/container.xml") || g_str_has_suffix(name, ".opf"));
		if (whole && pictures && is_picture(name)) {
			guint sz = picture_size(a);
			if (sz)
				g_hash_table_insert(pictures, g_strdup(name), GUINT_TO_POINTER(sz));
			continue;
		}
		if (!want) {
			archive_read_data_skip(a);
			continue;
		}
		g_hash_table_insert(t, g_strdup(name), read_entry(a, e));
		container |= !strcmp(name, "META-INF/container.xml");
		opf |= g_str_has_suffix(name, ".opf");
		if (!whole && container && opf)
			break;
	}
	archive_read_free(a);
	return t;
}

GBytes *epub_read(EBook *b, const char *name)
{
	GBytes *have = b->files ? g_hash_table_lookup(b->files, name) : NULL;
	if (have)
		return g_bytes_ref(have);
	struct archive *a = zip_open(b->path);
	if (!a)
		return NULL;
	GBytes *got = NULL;
	struct archive_entry *e;
	while (!got && archive_read_next_header(a, &e) == ARCHIVE_OK) {
		const char *n = archive_entry_pathname(e);
		if (n && !strcmp(n, name))
			got = read_entry(a, e);
		else
			archive_read_data_skip(a);
	}
	archive_read_free(a);
	return got;
}

/* ---- Names ---- */

/* href, relative to the file base (a name in the archive), as a name in the archive:
 * its %-escapes undone, its ".." and "." gone, any #fragment kept. */
char *epub_resolve(const char *base, const char *href)
{
	if (!href)
		return NULL;
	const char *hash = strchr(href, '#');
	char *path = hash ? g_strndup(href, hash - href) : g_strdup(href);
	char *decoded = g_uri_unescape_string(path, NULL);
	g_free(path);
	if (!decoded)
		return NULL;
	char *dir = base ? g_path_get_dirname(base) : g_strdup(".");
	char *joined = decoded[0] == '/' ? g_strdup(decoded + 1) : !strcmp(dir, ".") ? g_strdup(decoded) : g_strconcat(dir, "/", decoded, NULL);
	g_free(dir);
	g_free(decoded);
	/* Its parts, with . and .. taken out */
	char **parts = g_strsplit(joined, "/", -1);
	GPtrArray *out = g_ptr_array_new();
	for (char **p = parts; *p; p++) {
		if (!**p || !strcmp(*p, "."))
			continue;
		if (!strcmp(*p, "..")) {
			if (out->len)
				g_ptr_array_remove_index(out, out->len - 1);
			continue;
		}
		g_ptr_array_add(out, *p);
	}
	g_ptr_array_add(out, NULL);
	char *r = g_strjoinv("/", (char **)out->pdata);
	g_ptr_array_free(out, TRUE);
	g_strfreev(parts);
	g_free(joined);
	if (hash) {
		char *withf = g_strconcat(r, hash, NULL);
		g_free(r);
		r = withf;
	}
	return r;
}

/* ---- XML ---- */

static xmlDocPtr parse_xml(GBytes *b)
{
	if (!b)
		return NULL;
	gsize n;
	const char *d = g_bytes_get_data(b, &n);
	return xmlReadMemory(d, (int)n, NULL, NULL, XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING | XML_PARSE_RECOVER);
}

static gboolean named(xmlNodePtr n, const char *name)
{
	return n->type == XML_ELEMENT_NODE && !xmlStrcmp(n->name, (const xmlChar *)name);
}

static char *attr(xmlNodePtr n, const char *name)
{
	xmlChar *v = xmlGetProp(n, (const xmlChar *)name);
	char *r = v ? g_strdup((char *)v) : NULL;
	xmlFree(v);
	return r;
}

static char *text_of(xmlNodePtr n)
{
	xmlChar *c = xmlNodeGetContent(n);
	char *r = c ? g_strstrip(g_strdup((char *)c)) : NULL;
	xmlFree(c);
	if (r) {   /* runs of white space as one space */
		GString *s = g_string_new(NULL);
		gboolean sp = FALSE;
		for (const char *p = r; *p; p++) {
			if (g_ascii_isspace(*p)) {
				sp = TRUE;
				continue;
			}
			if (sp && s->len)
				g_string_append_c(s, ' ');
			sp = FALSE;
			g_string_append_c(s, *p);
		}
		g_free(r);
		r = g_string_free(s, FALSE);
	}
	return r;
}

static xmlNodePtr child(xmlNodePtr n, const char *name)
{
	for (xmlNodePtr c = n ? n->children : NULL; c; c = c->next)
		if (named(c, name))
			return c;
	return NULL;
}

/* ---- The table of contents ---- */

static void toc_add(EBook *b, const char *title, const char *href, int level)
{
	if (!title || !*title || !href)
		return;
	TocEntry *t = g_new0(TocEntry, 1);
	t->title = g_strdup(title);
	t->href = g_strdup(href);
	t->level = level;
	g_ptr_array_add(b->toc, t);
}

/* EPUB 3: <nav epub:type="toc"><ol><li><a href=…>…</a><ol>… */
static void nav_list(EBook *b, xmlNodePtr ol, const char *base, int level)
{
	for (xmlNodePtr li = ol ? ol->children : NULL; li; li = li->next) {
		if (!named(li, "li"))
			continue;
		for (xmlNodePtr c = li->children; c; c = c->next) {
			if (named(c, "a") || named(c, "span")) {
				char *href = attr(c, "href"), *t = text_of(c);
				char *full = href ? epub_resolve(base, href) : NULL;
				toc_add(b, t, full, level);
				g_free(full);
				g_free(href);
				g_free(t);
			} else if (named(c, "ol"))
				nav_list(b, c, base, level + 1);
		}
	}
}

static gboolean nav_find(EBook *b, xmlNodePtr n, const char *base)
{
	for (; n; n = n->next) {
		if (named(n, "nav")) {
			char *type = (char *)xmlGetNsProp(n, (const xmlChar *)"type", (const xmlChar *)"http://www.idpf.org/2007/ops");
			if (!type)
				type = (char *)xmlGetProp(n, (const xmlChar *)"type");
			gboolean toc = type && !strcmp(type, "toc");
			xmlFree(type);
			if (toc) {
				nav_list(b, child(n, "ol"), base, 0);
				return TRUE;
			}
		}
		if (n->children && nav_find(b, n->children, base))
			return TRUE;
	}
	return FALSE;
}

/* EPUB 2: <navMap><navPoint><navLabel><text>…</text></navLabel><content src=…/><navPoint>… */
static void ncx_points(EBook *b, xmlNodePtr parent, const char *base, int level)
{
	for (xmlNodePtr p = parent ? parent->children : NULL; p; p = p->next) {
		if (!named(p, "navPoint"))
			continue;
		xmlNodePtr label = child(p, "navLabel"), content = child(p, "content");
		char *t = label ? text_of(child(label, "text") ? child(label, "text") : label) : NULL, *src = content ? attr(content, "src") : NULL;
		char *full = src ? epub_resolve(base, src) : NULL;
		toc_add(b, t, full, level);
		g_free(full);
		g_free(src);
		g_free(t);
		ncx_points(b, p, base, level + 1);
	}
}

/* ---- Opening ---- */

void epub_free(EBook *b)
{
	if (!b)
		return;
	g_free(b->path);
	g_free(b->title);
	g_free(b->author);
	g_free(b->id);
	g_free(b->language);
	g_free(b->cover);
	if (b->spine)
		g_ptr_array_unref(b->spine);
	if (b->sizes)
		g_array_unref(b->sizes);
	for (guint i = 0; b->toc && i < b->toc->len; i++) {
		TocEntry *t = b->toc->pdata[i];
		g_free(t->title);
		g_free(t->href);
		g_free(t);
	}
	if (b->toc)
		g_ptr_array_unref(b->toc);
	if (b->files)
		g_hash_table_unref(b->files);
	if (b->pictures)
		g_hash_table_unref(b->pictures);
	g_free(b);
}

EBook *epub_open(const char *path, gboolean whole, GError **error)
{
	GHashTable *pictures = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GHashTable *files = read_texts(path, whole, pictures, error);
	if (!files) {
		g_hash_table_unref(pictures);
		return NULL;
	}
	EBook *b = g_new0(EBook, 1);
	b->pictures = pictures;
	b->path = g_strdup(path);
	b->files = files;
	b->spine = g_ptr_array_new_with_free_func(g_free);
	b->sizes = g_array_new(FALSE, FALSE, sizeof(gsize));
	b->toc = g_ptr_array_new();

	/* container.xml: where the package is */
	char *opf = NULL;
	xmlDocPtr c = parse_xml(g_hash_table_lookup(files, "META-INF/container.xml"));
	if (c) {   /* container > rootfiles > rootfile full-path=… */
		xmlNodePtr r = child(child(xmlDocGetRootElement(c), "rootfiles"), "rootfile");
		if (r)
			opf = attr(r, "full-path");
		xmlFreeDoc(c);
	}
	if (!opf) {   /* no container: the first package there is */
		GHashTableIter it;
		gpointer k;
		g_hash_table_iter_init(&it, files);
		while (!opf && g_hash_table_iter_next(&it, &k, NULL))
			if (g_str_has_suffix(k, ".opf"))
				opf = g_strdup(k);
	}
	xmlDocPtr pkg = opf ? parse_xml(g_hash_table_lookup(files, opf)) : NULL;
	if (!pkg) {
		g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "“%s” isn’t an EPUB book (it has no package).", path);
		g_free(opf);
		epub_free(b);
		return NULL;
	}
	xmlNodePtr root = xmlDocGetRootElement(pkg), meta = child(root, "metadata"), manifest = child(root, "manifest"), spine = child(root, "spine");
	char *cover_id = NULL;
	for (xmlNodePtr n = meta ? meta->children : NULL; n; n = n->next) {
		if (n->type != XML_ELEMENT_NODE)
			continue;
		if (!xmlStrcmp(n->name, (const xmlChar *)"title") && !b->title)
			b->title = text_of(n);
		else if (!xmlStrcmp(n->name, (const xmlChar *)"creator") && !b->author)
			b->author = text_of(n);
		else if (!xmlStrcmp(n->name, (const xmlChar *)"identifier") && !b->id)
			b->id = text_of(n);
		else if (!xmlStrcmp(n->name, (const xmlChar *)"language") && !b->language)
			b->language = text_of(n);
		else if (named(n, "meta")) {
			char *name = attr(n, "name");
			if (name && !strcmp(name, "cover") && !cover_id)
				cover_id = attr(n, "content");
			g_free(name);
		}
	}
	/* The manifest: id -> name; the cover; the nav document */
	GHashTable *ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	char *nav = NULL;
	for (xmlNodePtr n = manifest ? manifest->children : NULL; n; n = n->next) {
		if (!named(n, "item"))
			continue;
		char *id = attr(n, "id"), *href = attr(n, "href"), *props = attr(n, "properties"), *type = attr(n, "media-type");
		char *name = epub_resolve(opf, href);
		if (props && strstr(props, "cover-image") && !b->cover)
			b->cover = g_strdup(name);
		if (props && strstr(props, "nav") && !nav)
			nav = g_strdup(name);
		if (id && name)
			g_hash_table_insert(ids, g_strdup(id), g_strdup(name));
		/* (a picture whose name says it's the cover, failing all else) */
		if (!b->cover && !cover_id && type && g_str_has_prefix(type, "image/") && href && strstr(href, "cover"))
			b->cover = g_strdup(name);
		g_free(id);
		g_free(href);
		g_free(props);
		g_free(type);
		g_free(name);
	}
	if (cover_id && g_hash_table_lookup(ids, cover_id)) {
		g_free(b->cover);
		b->cover = g_strdup(g_hash_table_lookup(ids, cover_id));
	}
	g_free(cover_id);
	/* The spine: the chapters in order */
	char *ncx_id = spine ? attr(spine, "toc") : NULL;
	for (xmlNodePtr n = spine ? spine->children : NULL; n; n = n->next) {
		if (!named(n, "itemref"))
			continue;
		char *idref = attr(n, "idref");
		const char *name = idref ? g_hash_table_lookup(ids, idref) : NULL;
		if (name) {
			g_ptr_array_add(b->spine, g_strdup(name));
			GBytes *data = g_hash_table_lookup(files, name);
			gsize sz = data ? g_bytes_get_size(data) : 0;
			g_array_append_val(b->sizes, sz);
			b->total += sz;
		}
		g_free(idref);
	}
	/* The table of contents */
	if (whole && nav) {
		xmlDocPtr nd = parse_xml(g_hash_table_lookup(files, nav));
		if (nd) {
			nav_find(b, xmlDocGetRootElement(nd), nav);
			xmlFreeDoc(nd);
		}
	}
	const char *ncx = ncx_id ? g_hash_table_lookup(ids, ncx_id) : NULL;
	if (whole && !b->toc->len && ncx) {
		xmlDocPtr nd = parse_xml(g_hash_table_lookup(files, ncx));
		if (nd) {
			ncx_points(b, child(xmlDocGetRootElement(nd), "navMap"), ncx, 0);
			xmlFreeDoc(nd);
		}
	}
	g_free(ncx_id);
	g_free(nav);
	g_hash_table_unref(ids);
	xmlFreeDoc(pkg);
	g_free(opf);
	if (!b->title) {
		char *base = g_path_get_basename(path);
		char *dot = strrchr(base, '.');
		if (dot)
			*dot = 0;
		b->title = base;
	}
	if (!whole) {        /* (the library's look needed only the package) */
		g_hash_table_unref(b->files);
		b->files = NULL;
	}
	return b;
}

/* The cover, height pixels high, read from the book (the library, Reading Now). */
static void on_size(GdkPixbufLoader *l, int w, int h, gpointer p)
{
	int want = GPOINTER_TO_INT(p);
	if (h > want)
		gdk_pixbuf_loader_set_size(l, MAX(1, w * want / h), want);
}

GdkPixbuf *epub_cover(const char *path, int height)
{
	EBook *b = epub_open(path, FALSE, NULL);
	if (!b)
		return NULL;
	GdkPixbuf *pb = NULL;
	GBytes *data = b->cover ? epub_read(b, b->cover) : NULL;
	if (data) {
		GdkPixbufLoader *l = gdk_pixbuf_loader_new();
		g_signal_connect(l, "size-prepared", G_CALLBACK(on_size), GINT_TO_POINTER(height));
		gsize n;
		const guchar *d = g_bytes_get_data(data, &n);
		if (gdk_pixbuf_loader_write(l, d, n, NULL) && gdk_pixbuf_loader_close(l, NULL)) {
			pb = gdk_pixbuf_loader_get_pixbuf(l);
			if (pb)
				g_object_ref(pb);
		} else
			gdk_pixbuf_loader_close(l, NULL);
		g_object_unref(l);
		g_bytes_unref(data);
	}
	epub_free(b);
	return pb;
}
