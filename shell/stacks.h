/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * stacks.h: folders in the Dock (G4 Linux 27), as the Mac's Stacks.
 *
 * On the Dock's right, before the Trash: Downloads and Documents at first, and any
 * folder dragged onto that end of the Dock. Each shows its folder with its newest
 * thing stacked on it (View as Stack), or the folder alone (View as Folder). A click
 * opens it:
 *
 *   as a fan     up to ten of its things in an arc rising from the Dock, the first
 *                nearest, their names beside them, and "Open in Files" at the top;
 *   as a grid    a rounded panel of glass with its things in rows, scrolling if there
 *                are many, and "Open in Files" at its foot;
 *   automatic    the fan for ten things or fewer, the grid for more.
 *
 * Right-click: sort by date added or name, display as fan, grid or automatically, view
 * as folder or stack, open it, or take it off the Dock.
 *
 * In dock.conf: Folder= (a path, ~/..., or xdg:DOWNLOAD and the like), Sort=added|name,
 * Display=auto|fan|grid, View=stack|folder. "Date added" is when a thing last came into
 * the folder: the time its entry last changed (ctime), which a move or a download sets.
 * Pictures show as themselves, from Files' thumbnails (~/.cache/thumbnails, in the
 * freedesktop layout), which are made here if Files hasn't yet.
 *
 * Included by g4-shell.c after the menus' and popovers' helpers.
 */

enum { SORT_ADDED, SORT_NAME };
enum { DISP_AUTO, DISP_FAN, DISP_GRID };

typedef struct {
	char *name, *path, *type;
	gint64 added, mtime;
	gboolean dir;
	cairo_surface_t *thumb;          /* a picture's own small picture, or NULL */
} StackEnt;

struct Stack {
	char *path;                      /* the folder */
	char *spec;                      /* as dock.conf says it (xdg:DOWNLOAD...) */
	int sort, display;
	gboolean as_folder;
	GPtrArray *ents;                 /* StackEnt, in order */
	GFileMonitor *mon;
	guint reload, gen;
	Item *it;
};

#define FAN_MOST 10
#define FAN_S 44                     /* a fan's icons */
#define FAN_STEP 54                  /* from one to the next */
#define FAN_R 1950.0                 /* the arc's radius: it leans about 60 px over ten */

static void stack_ent_free(gpointer p)
{
	StackEnt *e = p;
	g_free(e->name);
	g_free(e->path);
	g_free(e->type);
	if (e->thumb)
		cairo_surface_destroy(e->thumb);
	g_free(e);
}

static void stack_free(Stack *s)
{
	if (!s)
		return;
	if (s->reload)
		g_source_remove(s->reload);
	if (s->mon) {
		g_signal_handlers_disconnect_matched(s->mon, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, s);
		g_object_unref(s->mon);
	}
	if (s->ents)
		g_ptr_array_unref(s->ents);
	g_free(s->path);
	g_free(s->spec);
	g_free(s);
}

/* "xdg:DOWNLOAD", "~/Work", "/srv/shared": the folder. */
static char *stack_resolve(const char *spec)
{
	static const struct { const char *name; GUserDirectory d; const char *fallback; } xdg[] = {
		{"DOWNLOAD", G_USER_DIRECTORY_DOWNLOAD, "Downloads"}, {"DOCUMENTS", G_USER_DIRECTORY_DOCUMENTS, "Documents"},
		{"PICTURES", G_USER_DIRECTORY_PICTURES, "Pictures"}, {"MUSIC", G_USER_DIRECTORY_MUSIC, "Music"},
		{"VIDEOS", G_USER_DIRECTORY_VIDEOS, "Videos"}, {"DESKTOP", G_USER_DIRECTORY_DESKTOP, "Desktop"}};
	if (g_str_has_prefix(spec, "xdg:")) {
		for (guint i = 0; i < G_N_ELEMENTS(xdg); i++)
			if (!g_ascii_strcasecmp(spec + 4, xdg[i].name)) {
				const char *d = g_get_user_special_dir(xdg[i].d);
				if (d && strcmp(d, g_get_home_dir()))
					return g_strdup(d);
				return g_build_filename(g_get_home_dir(), xdg[i].fallback, NULL);
			}
		return g_strdup(g_get_home_dir());
	}
	if (spec[0] == '~')
		return g_build_filename(g_get_home_dir(), spec + 1, NULL);
	return g_strdup(spec);
}

/* The folder's own icon: Downloads', Documents'..., else a plain folder's. */
static const char *stack_folder_icon(const char *path)
{
	static const struct { GUserDirectory d; const char *icon; } own[] = {
		{G_USER_DIRECTORY_DOWNLOAD, "folder-download"}, {G_USER_DIRECTORY_DOCUMENTS, "folder-documents"},
		{G_USER_DIRECTORY_PICTURES, "folder-pictures"}, {G_USER_DIRECTORY_MUSIC, "folder-music"},
		{G_USER_DIRECTORY_VIDEOS, "folder-videos"}, {G_USER_DIRECTORY_DESKTOP, "user-desktop"}};
	for (guint i = 0; i < G_N_ELEMENTS(own); i++) {
		const char *d = g_get_user_special_dir(own[i].d);
		if (d && !strcmp(d, path))
			return own[i].icon;
	}
	g_autofree char *base = g_path_get_basename(path);
	if (!strcmp(base, "Downloads"))
		return "folder-download";
	if (!strcmp(base, "Documents"))
		return "folder-documents";
	return "folder";
}

/* ---- Thumbnails: Files' cache (freedesktop's), filled here if need be ---- */

/* A picture's thumbnail, 128 pixels at most: from the cache if it's there and up to
 * date, else made (if `make`) and kept there for Files. (Runs on a thread.) */
static GdkPixbuf *stack_thumb(const char *path, const char *type, gint64 mtime, gboolean make)
{
	g_autofree char *uri = g_filename_to_uri(path, NULL, NULL);
	if (!uri)
		return NULL;
	g_autofree char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
	g_autofree char *name = g_strconcat(md5, ".png", NULL);
	g_autofree char *dir = g_build_filename(g_get_user_cache_dir(), "thumbnails", "normal", NULL);
	g_autofree char *file = g_build_filename(dir, name, NULL);
	char mt[32];
	snprintf(mt, sizeof mt, "%" G_GINT64_FORMAT, mtime);
	GdkPixbuf *pb = gdk_pixbuf_new_from_file(file, NULL);
	if (pb && g_strcmp0(gdk_pixbuf_get_option(pb, "tEXt::Thumb::MTime"), mt))
		g_clear_object(&pb);
	if (pb || !make || !type || !g_str_has_prefix(type, "image/"))
		return pb;
	GStatBuf st;
	if (g_stat(path, &st) != 0 || st.st_size > 40 << 20)
		return NULL;
	pb = gdk_pixbuf_new_from_file_at_scale(path, 128, 128, TRUE, NULL);
	if (!pb)
		return NULL;
	GdkPixbuf *o = gdk_pixbuf_apply_embedded_orientation(pb);
	g_object_unref(pb);
	pb = o;
	if (g_mkdir_with_parents(dir, 0700) == 0) {
		g_autofree char *tmp = g_strdup_printf("%s.g4d%u.tmp", file, (unsigned)getpid());
		if (gdk_pixbuf_save(pb, tmp, "png", NULL, "tEXt::Thumb::URI", uri, "tEXt::Thumb::MTime", mt,
				    "tEXt::Software", "G4 Linux Dock", NULL)) {
			g_chmod(tmp, 0600);
			if (g_rename(tmp, file) < 0)
				g_unlink(tmp);
		} else
			g_unlink(tmp);
	}
	return pb;
}

/* ---- Reading the folder (a thread) ---- */

typedef struct { char *path; int sort; guint gen; GPtrArray *ents; Stack *s; } StackLoad;

/* By name as people count: "Photo 9" before "Photo 10", any case. */
static int by_name_natural(gconstpointer a, gconstpointer b)
{
	const StackEnt *x = *(StackEnt *const *)a, *y = *(StackEnt *const *)b;
	g_autofree char *p = g_utf8_casefold(x->name, -1), *q = g_utf8_casefold(y->name, -1);
	int c = strverscmp(p, q);
	return c ? c : strcmp(x->name, y->name);
}
/* Newest first; things that came at the same moment, by name. */
static int by_added(gconstpointer a, gconstpointer b)
{
	const StackEnt *x = *(StackEnt *const *)a, *y = *(StackEnt *const *)b;
	return x->added != y->added ? (x->added < y->added ? 1 : -1) : by_name_natural(a, b);
}

static void stack_load_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src; (void)c;
	StackLoad *l = data;
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
	l->ents = g_ptr_array_new_with_free_func(stack_ent_free);
	g_autoptr(GFile) f = g_file_new_for_path(l->path);
	g_autoptr(GFileEnumerator) en = g_file_enumerate_children(
		f, "standard::name,standard::type,standard::fast-content-type,standard::is-hidden,standard::is-backup,"
		   "time::modified,time::changed", G_FILE_QUERY_INFO_NONE, NULL, NULL);
	GFileInfo *info;
	while (en && (info = g_file_enumerator_next_file(en, NULL, NULL))) {
		const char *name = g_file_info_get_name(info);
		if (name[0] != '.' && !g_file_info_get_is_hidden(info) && !g_file_info_get_is_backup(info) &&
		    !g_str_has_suffix(name, ".part") && !g_str_has_suffix(name, ".crdownload")) {
			StackEnt *e = g_new0(StackEnt, 1);
			e->name = g_strdup(name);
			e->path = g_build_filename(l->path, name, NULL);
			e->dir = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
			const char *type = g_file_info_get_attribute_string(info, "standard::fast-content-type");
			e->type = g_strdup(e->dir ? "inode/directory" : type ? type : "application/octet-stream");
			e->mtime = g_file_info_get_attribute_uint64(info, "time::modified");
			e->added = MAX(e->mtime, (gint64)g_file_info_get_attribute_uint64(info, "time::changed"));
			g_ptr_array_add(l->ents, e);
		}
		g_object_unref(info);
	}
	g_ptr_array_sort(l->ents, l->sort == SORT_NAME ? by_name_natural : by_added);
	/* The pictures among the first few: their own small pictures (made if need be);
	 * further down, only those Files has made already. */
	for (guint i = 0; i < l->ents->len && i < 60; i++) {
		StackEnt *e = l->ents->pdata[i];
		if (e->dir || !g_str_has_prefix(e->type, "image/"))
			continue;
		GdkPixbuf *pb = stack_thumb(e->path, e->type, e->mtime, i < 24);
		if (pb) {
			e->thumb = gdk_cairo_surface_create_from_pixbuf(pb, 1, NULL);
			g_object_unref(pb);
		}
	}
	g_task_return_boolean(t, TRUE);
}

static void stack_load_free(gpointer p)
{
	StackLoad *l = p;
	g_free(l->path);
	if (l->ents)
		g_ptr_array_unref(l->ents);
	g_free(l);
}

static void stack_compose(Stack *s);
static void stack_pop_refresh(Stack *s);

static gboolean stack_alive(Stack *s)
{
	for (guint i = 0; items && i < items->len; i++)
		if (((Item *)items->pdata[i])->stack == s)
			return TRUE;
	return FALSE;
}

static void stack_loaded(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)src; (void)u;
	StackLoad *l = g_task_get_task_data(G_TASK(res));
	Stack *s = l->s;
	if (!stack_alive(s) || l->gen != s->gen)
		return;
	if (s->ents)
		g_ptr_array_unref(s->ents);
	s->ents = g_steal_pointer(&l->ents);
	stack_compose(s);
	stack_pop_refresh(s);
}

static void stack_load(Stack *s)
{
	StackLoad *l = g_new0(StackLoad, 1);
	l->path = g_strdup(s->path);
	l->sort = s->sort;
	l->gen = ++s->gen;
	l->s = s;
	GTask *t = g_task_new(NULL, NULL, stack_loaded, NULL);
	g_task_set_task_data(t, l, stack_load_free);
	g_task_run_in_thread(t, stack_load_thread);
	g_object_unref(t);
}

static gboolean stack_reload(gpointer p)
{
	Stack *s = p;
	s->reload = 0;
	stack_load(s);
	return G_SOURCE_REMOVE;
}

/* Something came, went or changed in the folder: read it again in a moment (a download
 * changes it many times a second). */
static void stack_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent ev, gpointer p)
{
	(void)m; (void)f; (void)o;
	Stack *s = p;
	if (ev == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED || ev == G_FILE_MONITOR_EVENT_PRE_UNMOUNT)
		return;
	if (s->reload)
		g_source_remove(s->reload);
	s->reload = g_timeout_add(900, stack_reload, s);
}

/* ---- The Dock's icon for it ---- */

/* An icon for a kind of file, from the icon theme, at a size; kept. */
static cairo_surface_t *type_icon(const char *type, int size)
{
	static GHashTable *cache;
	if (!cache)
		cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)cairo_surface_destroy);
	g_autofree char *key = g_strdup_printf("%s@%d", type, size);
	cairo_surface_t *s = g_hash_table_lookup(cache, key);
	if (s)
		return s;
	g_autoptr(GIcon) gi = !strcmp(type, "inode/directory") ? g_themed_icon_new("folder") : g_content_type_get_icon(type);
	GtkIconInfo *ii = gtk_icon_theme_lookup_by_gicon(gtk_icon_theme_get_default(), gi, size, GTK_ICON_LOOKUP_FORCE_SIZE);
	if (!ii)
		ii = gtk_icon_theme_lookup_icon(gtk_icon_theme_get_default(), "text-x-generic", size, GTK_ICON_LOOKUP_FORCE_SIZE);
	GdkPixbuf *p = ii ? gtk_icon_info_load_icon(ii, NULL) : NULL;
	if (ii)
		g_object_unref(ii);
	s = p ? gdk_cairo_surface_create_from_pixbuf(p, 1, NULL) : cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
	if (p)
		g_object_unref(p);
	g_hash_table_insert(cache, g_steal_pointer(&key), s);
	return s;
}

/* A thing's picture in a square of `size`: a picture's own with a white edge (as a
 * print), or its kind's icon. */
static void ent_draw(cairo_t *cr, StackEnt *e, double x, double y, double size, gboolean shadow)
{
	if (e->thumb) {
		double w = cairo_image_surface_get_width(e->thumb), h = cairo_image_surface_get_height(e->thumb);
		double k = (size - 4) / MAX(w, h), dw = w * k, dh = h * k;
		double px = x + (size - dw) / 2, py = y + (size - dh) / 2;
		if (shadow) {
			cairo_rectangle(cr, px - 2, py - 1, dw + 4, dh + 4);
			cairo_set_source_rgba(cr, 0, 0, 0, .22);
			cairo_fill(cr);
		}
		cairo_rectangle(cr, px - 2, py - 2, dw + 4, dh + 4);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill(cr);
		cairo_save(cr);
		cairo_translate(cr, px, py);
		cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, e->thumb, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
		cairo_paint(cr);
		cairo_restore(cr);
		return;
	}
	int px = size <= 48 ? 48 : size <= 64 ? 64 : 128;
	cairo_surface_t *s = type_icon(e->type, px);
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, size / px, size / px);
	cairo_set_source_surface(cr, s, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	cairo_restore(cr);
}

/* The Dock's picture of it: the folder, and on it the newest things, stacked a little
 * askew, the newest on top. */
static void stack_compose(Stack *s)
{
	Item *it = s->it;
	cairo_surface_t *folder = icon_named(stack_folder_icon(s->path));
	if (!folder)
		folder = icon_named("folder");
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ICON_SRC, ICON_SRC);
	cairo_t *cr = cairo_create(out);
	if (folder) {
		cairo_set_source_surface(cr, folder, 0, 0);
		cairo_paint(cr);
		cairo_surface_destroy(folder);
	}
	int n = s->as_folder || !s->ents ? 0 : MIN(3, (int)s->ents->len);
	/* Dated order for the picture, whatever the sort: what's newest is what's on top. */
	StackEnt *pick[3] = {NULL, NULL, NULL};
	if (n) {
		g_autoptr(GPtrArray) newest = g_ptr_array_new();
		for (guint i = 0; i < s->ents->len; i++)
			g_ptr_array_add(newest, s->ents->pdata[i]);
		if (s->sort != SORT_ADDED)
			g_ptr_array_sort(newest, by_added);
		for (int i = 0; i < n; i++)
			pick[i] = newest->pdata[i];
	}
	static const double tilt[] = {0, -.10, .08}, dx[] = {0, -10, 9}, dy[] = {0, -6, -4};
	for (int i = n - 1; i >= 0; i--) {
		double size = ICON_SRC * .70;
		cairo_save(cr);
		cairo_translate(cr, ICON_SRC / 2.0 + dx[i], ICON_SRC * .58 + dy[i]);
		cairo_rotate(cr, tilt[i]);
		ent_draw(cr, pick[i], -size / 2, -size / 2, size, TRUE);
		cairo_restore(cr);
	}
	cairo_destroy(cr);
	if (it->icon)
		cairo_surface_destroy(it->icon);
	it->icon = out;
	if (dock)
		gtk_widget_queue_draw(dock);
}

/* ---- The fan and the grid ---- */

enum { POP_FAN, POP_GRID };
#define GRID_CELL_W 88
#define GRID_CELL_H 88
#define GRID_HEAD 34
#define GRID_FOOT 34
#define GRID_ARROW 10

typedef struct {
	double cx, cy, angle;            /* the icon's middle, on the screen, and the row's tilt */
	double label_w;
} FanRow;

static struct {
	GtkWidget *win;
	Stack *s;
	int kind, hover, down;
	int x, y, w, h;                  /* on the screen */
	int n;                           /* things shown (the fan: up to ten) */
	FanRow rows[FAN_MOST + 1];       /* the fan's rows, and its top one */
	gboolean right;                  /* the fan's labels on the right (a stack in the Dock's left half) */
	int cols, scroll, scroll_max, arrow_x;
	cairo_surface_t *back;           /* the screen under it (drawn on, without the compositor) */
} sp;

static gboolean sp_glass(void) { return gdk_screen_is_composited(gdk_screen_get_default()); }

static PangoLayout *sp_text(const char *text, const char *font, int width, PangoEllipsizeMode e)
{
	PangoLayout *l = gtk_widget_create_pango_layout(sp.win ? sp.win : dock, text);
	PangoFontDescription *f = pango_font_description_from_string(font);
	pango_layout_set_font_description(l, f);
	pango_font_description_free(f);
	if (width > 0) {
		pango_layout_set_width(l, width * PANGO_SCALE);
		pango_layout_set_ellipsize(l, e);
	}
	return l;
}

static char *sp_more_label(void)
{
	int more = sp.s->ents ? (int)sp.s->ents->len - sp.n : 0;
	return more > 0 ? g_strdup_printf("%d More in Files", more) : g_strdup("Open in Files");
}

/* The fan's rows: the first nearest the Dock, rising and leaning away from the Dock's
 * middle a little more at each step, as Catalina's. */
static void fan_layout(int ax, int top)
{
	sp.right = ax < SW / 2;
	int dir = sp.right ? -1 : 1;     /* which way it leans: towards the screen's nearer edge */
	for (int i = 0; i <= sp.n; i++) {
		double h = 12 + FAN_S / 2.0 + i * FAN_STEP;
		double lean = FAN_R - sqrt(FAN_R * FAN_R - h * h);
		FanRow *r = &sp.rows[i];
		r->cx = ax + dir * lean;
		r->cy = top - h;
		r->angle = dir * asin(h / FAN_R) * .7;
		g_autofree char *label = i < sp.n ? g_strdup(((StackEnt *)sp.s->ents->pdata[i])->name) : sp_more_label();
		PangoLayout *l = sp_text(label, "Inter Medium 9", 190, PANGO_ELLIPSIZE_MIDDLE);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		g_object_unref(l);
		r->label_w = lw + 20;
	}
	/* The window: everything, turned, with room for the shadows. */
	double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
	for (int i = 0; i <= sp.n; i++) {
		FanRow *r = &sp.rows[i];
		double s = i < sp.n ? FAN_S : 38;
		double l = sp.right ? -s / 2 : -s / 2 - 8 - r->label_w, rr = sp.right ? s / 2 + 8 + r->label_w : s / 2;
		double xs[] = {l, rr, l, rr}, ys[] = {-s / 2, -s / 2, s / 2, s / 2};
		for (int k = 0; k < 4; k++) {
			double X = r->cx + xs[k] * cos(r->angle) - ys[k] * sin(r->angle);
			double Y = r->cy + xs[k] * sin(r->angle) + ys[k] * cos(r->angle);
			x0 = MIN(x0, X); x1 = MAX(x1, X); y0 = MIN(y0, Y); y1 = MAX(y1, Y);
		}
	}
	sp.x = (int)floor(x0) - 6;
	sp.y = (int)floor(y0) - 6;
	sp.w = (int)ceil(x1) - sp.x + 6;
	sp.h = (int)ceil(y1) - sp.y + 8;
	if (sp.x < 0) {
		for (int i = 0; i <= sp.n; i++) sp.rows[i].cx -= sp.x;
		sp.x = 0;
	}
	if (sp.x + sp.w > SW) {
		int off = sp.x + sp.w - SW;
		for (int i = 0; i <= sp.n; i++) sp.rows[i].cx -= off;
		sp.x -= off;
	}
}

/* A rounded label, as Catalina's: light grey, or blue under the pointer. */
static void pill(cairo_t *cr, double x, double y, double w, double h, gboolean hot)
{
	rounded(cr, x, y + 1, w, h, h / 2);
	cairo_set_source_rgba(cr, 0, 0, 0, .16);
	cairo_fill(cr);
	rounded(cr, x, y, w, h, h / 2);
	if (hot)
		set_accent(cr, 1);
	else
		set_look(cr, 0xededf0, 0x2c2c2e, look_dark ? .92 : .96);
	cairo_fill(cr);
}

static void fan_draw(cairo_t *cr)
{
	for (int i = sp.n; i >= 0; i--) {
		FanRow *r = &sp.rows[i];
		gboolean hot = sp.hover == i;
		cairo_save(cr);
		cairo_translate(cr, r->cx - sp.x, r->cy - sp.y);
		cairo_rotate(cr, r->angle);
		double s = i < sp.n ? FAN_S : 38;
		double lx = sp.right ? s / 2 + 8 : -s / 2 - 8 - r->label_w;
		pill(cr, lx, -11, r->label_w, 22, hot);
		g_autofree char *label = i < sp.n ? g_strdup(((StackEnt *)sp.s->ents->pdata[i])->name) : sp_more_label();
		PangoLayout *l = sp_text(label, "Inter Medium 9", 190, PANGO_ELLIPSIZE_MIDDLE);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_move_to(cr, lx + (r->label_w - lw) / 2, -lh / 2.0);
		if (hot)
			cairo_set_source_rgb(cr, 1, 1, 1);
		else
			set_look(cr, 0x1c1c1f, 0xe5e5e7, 1);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		if (i < sp.n) {
			ent_draw(cr, sp.s->ents->pdata[i], -s / 2, -s / 2, s, TRUE);
			if (hot && sp.down == i) {
				rounded(cr, -s / 2, -s / 2, s, s, 6);
				cairo_set_source_rgba(cr, 0, 0, 0, .25);
				cairo_fill(cr);
			}
		} else {
			/* Open in Files: a round button with an arrow curling forward. */
			cairo_arc(cr, 0, 1, s / 2, 0, 2 * G_PI);
			cairo_set_source_rgba(cr, 0, 0, 0, .16);
			cairo_fill(cr);
			cairo_arc(cr, 0, 0, s / 2, 0, 2 * G_PI);
			if (hot)
				set_accent(cr, 1);
			else
				set_look(cr, 0xededf0, 0x2c2c2e, look_dark ? .92 : .96);
			cairo_fill(cr);
			if (hot)
				cairo_set_source_rgb(cr, 1, 1, 1);
			else
				set_look(cr, 0x404045, 0xe5e5e7, 1);
			/* An arrow rising from the lower left and curving forward, to the right. */
			cairo_set_line_width(cr, 2.4);
			cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
			cairo_move_to(cr, -7, 8);
			cairo_curve_to(cr, -7, -1, -3, -4, 4, -4);
			cairo_stroke(cr);
			cairo_move_to(cr, 3, -9.5);
			cairo_line_to(cr, 9.5, -4);
			cairo_line_to(cr, 3, 1.5);
			cairo_close_path(cr);
			cairo_fill(cr);
		}
		cairo_restore(cr);
	}
}

/* ---- The grid ---- */

static int grid_rows_total(void) { return sp.s->ents ? ((int)sp.s->ents->len + sp.cols - 1) / sp.cols : 0; }

static void grid_layout(int ax, int top)
{
	int n = sp.s->ents ? (int)sp.s->ents->len : 0;
	sp.n = n;
	sp.cols = CLAMP((int)ceil(sqrt(n * 1.6)), 3, 6);
	int rows = MAX(1, grid_rows_total());
	int room = top - BAR - 24 - GRID_HEAD - GRID_FOOT - GRID_ARROW;
	int shown = MIN(rows, MAX(1, room / GRID_CELL_H));
	sp.w = sp.cols * GRID_CELL_W + 28;
	sp.h = GRID_HEAD + shown * GRID_CELL_H + GRID_FOOT + GRID_ARROW;
	sp.x = CLAMP(ax - sp.w / 2, 6, SW - sp.w - 6);
	sp.y = top - 6 - sp.h;
	sp.arrow_x = CLAMP(ax - sp.x, 24, sp.w - 24);
	sp.scroll_max = MAX(0, rows * GRID_CELL_H - shown * GRID_CELL_H);
	sp.scroll = MIN(sp.scroll, sp.scroll_max);
}

static void grid_shape_path(cairo_t *cr)
{
	double w = sp.w, h = sp.h - GRID_ARROW, r = 12, ax = sp.arrow_x;
	cairo_new_sub_path(cr);
	cairo_arc(cr, w - r - .5, r + .5, r, -G_PI / 2, 0);
	cairo_arc(cr, w - r - .5, h - r - .5, r, 0, G_PI / 2);
	cairo_line_to(cr, ax + GRID_ARROW + 1, h - .5);
	cairo_line_to(cr, ax, h - .5 + GRID_ARROW);
	cairo_line_to(cr, ax - GRID_ARROW - 1, h - .5);
	cairo_arc(cr, r + .5, h - r - .5, r, G_PI / 2, G_PI);
	cairo_arc(cr, r + .5, r + .5, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

static void grid_draw(cairo_t *cr)
{
	grid_shape_path(cr);
	set_look(cr, 0xf6f6f7, 0x2b2b2e, sp_glass() ? .93 : 1);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .25);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	/* The folder's name at the top. */
	g_autofree char *base = g_filename_display_basename(sp.s->path);
	PangoLayout *l = sp_text(base, "Inter SemiBold 10", sp.w - 40, PANGO_ELLIPSIZE_END);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	cairo_move_to(cr, (sp.w - lw) / 2.0, (GRID_HEAD - lh) / 2.0 + 1);
	set_look(cr, 0x1c1c1f, 0xe5e5e7, 1);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	cairo_rectangle(cr, 14, GRID_HEAD - 1, sp.w - 28, 1);
	set_look(cr, 0x000000, 0xffffff, .08);
	cairo_fill(cr);
	int body = sp.h - GRID_ARROW - GRID_HEAD - GRID_FOOT;
	cairo_save(cr);
	cairo_rectangle(cr, 0, GRID_HEAD, sp.w, body);
	cairo_clip(cr);
	for (int i = 0; i < sp.n; i++) {
		int row = i / sp.cols, col = i % sp.cols;
		double x = 14 + col * GRID_CELL_W, y = GRID_HEAD + row * GRID_CELL_H - sp.scroll;
		if (y + GRID_CELL_H < GRID_HEAD || y > GRID_HEAD + body)
			continue;
		StackEnt *e = sp.s->ents->pdata[i];
		if (sp.hover == i) {
			rounded(cr, x + 3, y + 3, GRID_CELL_W - 6, GRID_CELL_H - 6, 8);
			set_look(cr, 0x000000, 0xffffff, sp.down == i ? .16 : .08);
			cairo_fill(cr);
		}
		ent_draw(cr, e, x + (GRID_CELL_W - 52) / 2.0, y + 7, 52, TRUE);
		PangoLayout *t = sp_text(e->name, "Inter 9", GRID_CELL_W - 10, PANGO_ELLIPSIZE_MIDDLE);
		pango_layout_get_pixel_size(t, &lw, &lh);
		cairo_move_to(cr, x + (GRID_CELL_W - lw) / 2.0, y + 64);
		set_look(cr, 0x1c1c1f, 0xe5e5e7, 1);
		pango_cairo_show_layout(cr, t);
		g_object_unref(t);
	}
	cairo_restore(cr);
	if (sp.scroll_max > 0) {
		/* A thin bar for how far down it's scrolled. */
		double track = body - 8, len = MAX(24, track * body / (body + sp.scroll_max));
		double at = GRID_HEAD + 4 + (track - len) * sp.scroll / sp.scroll_max;
		rounded(cr, sp.w - 8, at, 4, len, 2);
		cairo_set_source_rgba(cr, 0, 0, 0, .25);
		cairo_fill(cr);
	}
	/* The foot: Open in Files. */
	double fy = sp.h - GRID_ARROW - GRID_FOOT;
	cairo_rectangle(cr, 14, fy, sp.w - 28, 1);
	set_look(cr, 0x000000, 0xffffff, .08);
	cairo_fill(cr);
	l = sp_text("Open in Files  ›", "Inter Medium 10", 0, PANGO_ELLIPSIZE_NONE);
	pango_layout_get_pixel_size(l, &lw, &lh);
	cairo_move_to(cr, 18, fy + (GRID_FOOT - lh) / 2.0);
	set_accent(cr, sp.hover == -2 ? 1 : .85);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
}

/* ---- The window both are drawn in ---- */

static cairo_surface_t *sp_render(void)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sp.w, sp.h);
	cairo_t *cr = cairo_create(s);
	if (sp.kind == POP_FAN)
		fan_draw(cr);
	else
		grid_draw(cr);
	cairo_destroy(cr);
	return s;
}

/* Without the compositor: the window's shape is wherever it's drawn (from the alpha). */
static void sp_shape(cairo_surface_t *s)
{
	cairo_surface_flush(s);
	unsigned char *d = cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s);
	cairo_region_t *reg = cairo_region_create();
	for (int y = 0; y < sp.h; y++) {
		guint32 *row = (guint32 *)(d + y * stride);
		for (int x = 0; x < sp.w;) {
			while (x < sp.w && (row[x] >> 24) < 24)
				x++;
			int x0 = x;
			while (x < sp.w && (row[x] >> 24) >= 24)
				x++;
			if (x > x0) {
				cairo_rectangle_int_t q = {x0, y, x - x0, 1};
				cairo_region_union_rectangle(reg, &q);
			}
		}
	}
	gdk_window_shape_combine_region(gtk_widget_get_window(sp.win), reg, 0, 0);
	cairo_region_destroy(reg);
}

static gboolean sp_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	cairo_surface_t *s = sp_render();
	if (sp_glass()) {
		cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
		cairo_set_source_surface(cr, s, 0, 0);
		cairo_paint(cr);
	} else {
		/* On what was under it, so the soft edges blend as they would with a compositor. */
		if (sp.back) {
			cairo_set_source_surface(cr, sp.back, 0, 0);
			cairo_paint(cr);
		}
		cairo_set_source_surface(cr, s, 0, 0);
		cairo_paint(cr);
	}
	cairo_surface_destroy(s);
	return TRUE;
}

static void sp_close(void)
{
	if (!sp.win)
		return;
	grab_release();
	gtk_widget_destroy(sp.win);
	sp.win = NULL;
	g_clear_pointer(&sp.back, cairo_surface_destroy);
	sp.s = NULL;
}

static int fan_hit(double x, double y)
{
	for (int i = 0; i <= sp.n; i++) {
		FanRow *r = &sp.rows[i];
		/* Into the row's own frame, turned back. */
		double dx = x + sp.x - r->cx, dy = y + sp.y - r->cy;
		double lx = dx * cos(-r->angle) - dy * sin(-r->angle), ly = dx * sin(-r->angle) + dy * cos(-r->angle);
		double s = i < sp.n ? FAN_S : 38;
		double l = sp.right ? -s / 2 : -s / 2 - 8 - r->label_w, rr = sp.right ? s / 2 + 8 + r->label_w : s / 2;
		if (lx >= l && lx <= rr && ly >= -s / 2 - 2 && ly <= s / 2 + 2)
			return i;
	}
	return -1;
}

static int grid_hit(double x, double y)
{
	double fy = sp.h - GRID_ARROW - GRID_FOOT;
	if (y >= fy && y < fy + GRID_FOOT && x < sp.w / 2)
		return -2;
	if (y < GRID_HEAD || y >= fy || x < 14 || x >= 14 + sp.cols * GRID_CELL_W)
		return -1;
	int col = (int)(x - 14) / GRID_CELL_W, row = (int)(y - GRID_HEAD + sp.scroll) / GRID_CELL_H;
	int i = row * sp.cols + col;
	return i < sp.n ? i : -1;
}

static void stack_open_folder(Stack *s)
{
	g_autofree char *q = g_shell_quote(s->path);
	g_autofree char *cmd = g_strdup_printf("exec g4-files %s", q);
	run(cmd);
}

static void ent_open(StackEnt *e)
{
	if (e->dir) {
		g_autofree char *q = g_shell_quote(e->path);
		g_autofree char *cmd = g_strdup_printf("exec g4-files %s", q);
		run(cmd);
		return;
	}
	g_autofree char *uri = g_filename_to_uri(e->path, NULL, NULL);
	if (!uri || !g_app_info_launch_default_for_uri(uri, NULL, NULL)) {
		g_autofree char *q = g_shell_quote(e->path);
		g_autofree char *cmd = g_strdup_printf("exec g4-files %s", q);
		run(cmd);
	}
}

static int sp_hit(double x, double y) { return sp.kind == POP_FAN ? fan_hit(x, y) : grid_hit(x, y); }

static gboolean sp_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)w; (void)u;
	int h = sp_hit(e->x, e->y);
	if (h != sp.hover) {
		sp.hover = h;
		gtk_widget_queue_draw(sp.win);
	}
	return TRUE;
}

static gboolean sp_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (e->type != GDK_BUTTON_PRESS)
		return TRUE;
	if (e->x < 0 || e->y < 0 || e->x >= sp.w || e->y >= sp.h || sp_hit(e->x, e->y) == -1) {
		sp_close();                      /* a click anywhere else: away */
		return TRUE;
	}
	sp.down = sp_hit(e->x, e->y);
	gtk_widget_queue_draw(sp.win);
	return TRUE;
}

static gboolean sp_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (!sp.win)
		return TRUE;
	int h = sp_hit(e->x, e->y), was = sp.down;
	sp.down = -1;
	if (e->button != 1 || h != was || h == -1) {
		gtk_widget_queue_draw(sp.win);
		return TRUE;
	}
	Stack *s = sp.s;
	gboolean folder = (sp.kind == POP_FAN && h == sp.n) || h == -2;
	StackEnt *ent = !folder && h >= 0 && h < sp.n ? s->ents->pdata[h] : NULL;
	sp_close();
	if (folder)
		stack_open_folder(s);
	else if (ent)
		ent_open(ent);
	return TRUE;
}

static gboolean sp_scroll(GtkWidget *w, GdkEventScroll *e, gpointer u)
{
	(void)w; (void)u;
	if (sp.kind != POP_GRID || !sp.scroll_max)
		return TRUE;
	double dy = e->direction == GDK_SCROLL_DOWN ? 1 : e->direction == GDK_SCROLL_UP ? -1 : 0;
	if (e->direction == GDK_SCROLL_SMOOTH)
		dy = e->delta_y;
	sp.scroll = CLAMP(sp.scroll + (int)(dy * GRID_CELL_H / 2), 0, sp.scroll_max);
	sp.hover = grid_hit(e->x, e->y);
	gtk_widget_queue_draw(sp.win);
	return TRUE;
}

static gboolean sp_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	if (e->keyval == GDK_KEY_Escape)
		sp_close();
	return TRUE;
}

/* Lay it out for the stack, and size and shape the window to it. */
static void sp_place(void)
{
	Stack *s = sp.s;
	Item *it = s->it;
	int ax = (SW - dock_w) / 2 + it->x + ICON / 2, top = SH - DOCK_H - DOCK_UP;
	int n = s->ents ? (int)s->ents->len : 0;
	int disp = s->display == DISP_AUTO ? (n <= FAN_MOST ? DISP_FAN : DISP_GRID) : s->display;
	sp.kind = disp == DISP_FAN ? POP_FAN : POP_GRID;
	if (sp.kind == POP_FAN) {
		sp.n = MIN(n, FAN_MOST);
		fan_layout(ax, top);
	} else
		grid_layout(ax, top);
	gtk_widget_set_size_request(sp.win, sp.w, sp.h);
	gtk_window_resize(GTK_WINDOW(sp.win), sp.w, sp.h);
	/* (Over the Dock, on the main display: sp.x and sp.y count from its corner.) */
	gtk_window_move(GTK_WINDOW(sp.win), MX + sp.x, MY + sp.y);
	if (gtk_widget_get_realized(sp.win))
		gdk_window_move_resize(gtk_widget_get_window(sp.win), MX + sp.x, MY + sp.y, sp.w, sp.h);
	if (!sp_glass()) {
		if (!gtk_widget_get_visible(sp.win)) {
			g_clear_pointer(&sp.back, cairo_surface_destroy);
			sp.back = grab_screen(sp.x, sp.y, sp.w, sp.h);
		}
		cairo_surface_t *r = sp_render();
		sp_shape(r);
		cairo_surface_destroy(r);
	}
	gtk_widget_queue_draw(sp.win);
}

/* The folder changed while it's open: shown again as it is now. Without the compositor
 * a fan or grid of another size would need the screen under it read again, which it
 * now covers: so it closes instead, to be opened afresh. */
static void stack_pop_refresh(Stack *s)
{
	if (!sp.win || sp.s != s)
		return;
	int x = sp.x, y = sp.y, w = sp.w, h = sp.h, kind = sp.kind;
	cairo_surface_t *back = sp.back ? cairo_surface_reference(sp.back) : NULL;
	sp.hover = sp.down = -1;
	gboolean visible = TRUE;
	g_clear_pointer(&sp.back, cairo_surface_destroy);
	if (!sp_glass()) {
		/* sp_place reads the screen only for a window not yet shown: keep the old one. */
		sp.back = back;
		back = NULL;
	}
	sp_place();
	if (back)
		cairo_surface_destroy(back);
	if (!sp_glass() && (x != sp.x || y != sp.y || w != sp.w || h != sp.h || kind != sp.kind))
		visible = FALSE;
	if (!visible)
		sp_close();
}

/* A click on a stack in the Dock: its fan or grid (or, the second time, away again). */
static void stack_open(Item *it)
{
	Stack *s = it->stack;
	if (sp.win) {
		gboolean same = sp.s == s;
		sp_close();
		if (same)
			return;
	}
	if (!s->ents || !s->ents->len) {
		/* Nothing in it (or not read yet): the folder itself. */
		stack_open_folder(s);
		return;
	}
	sp.s = s;
	sp.hover = sp.down = -1;
	sp.scroll = 0;
	sp.win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_widget_set_app_paintable(sp.win, TRUE);
	GdkScreen *scr = gtk_widget_get_screen(sp.win);
	if (sp_glass() && gdk_screen_get_rgba_visual(scr))
		gtk_widget_set_visual(sp.win, gdk_screen_get_rgba_visual(scr));
	gtk_widget_add_events(sp.win, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
					      GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(sp.win, "draw", G_CALLBACK(sp_draw), NULL);
	g_signal_connect(sp.win, "motion-notify-event", G_CALLBACK(sp_motion), NULL);
	g_signal_connect(sp.win, "button-press-event", G_CALLBACK(sp_press), NULL);
	g_signal_connect(sp.win, "button-release-event", G_CALLBACK(sp_release), NULL);
	g_signal_connect(sp.win, "scroll-event", G_CALLBACK(sp_scroll), NULL);
	g_signal_connect(sp.win, "key-press-event", G_CALLBACK(sp_key), NULL);
	gtk_widget_realize(sp.win);
	sp_place();
	gtk_widget_show(sp.win);
	grab_hold(sp.win, NULL, TRUE);
}

/* ---- Keeping them in dock.conf ---- */

static const char *stack_sort_name(int v) { return v == SORT_NAME ? "name" : "added"; }
static const char *stack_disp_name(int v) { return v == DISP_FAN ? "fan" : v == DISP_GRID ? "grid" : "auto"; }

/* The Dock as it is now, written to ~/.config/g4linux/dock.conf: each kept item with
 * what its settings said, and the stacks with theirs. */
static void dock_save(void)
{
	g_autoptr(GKeyFile) was = settings("dock.conf");
	g_autoptr(GKeyFile) k = g_key_file_new();
	for (guint i = 0; i < items->len; i++) {
		Item *it = items->pdata[i];
		if (!it->pinned)
			continue;
		g_auto(GStrv) keys = g_key_file_get_keys(was, it->name, NULL, NULL);
		for (char **key = keys; key && *key; key++) {
			g_autofree char *v = g_key_file_get_value(was, it->name, *key, NULL);
			if (v)
				g_key_file_set_value(k, it->name, *key, v);
		}
		if (it->stack) {
			Stack *s = it->stack;
			g_key_file_set_string(k, it->name, "Folder", s->spec);
			g_key_file_set_string(k, it->name, "Sort", stack_sort_name(s->sort));
			g_key_file_set_string(k, it->name, "Display", stack_disp_name(s->display));
			g_key_file_set_string(k, it->name, "View", s->as_folder ? "folder" : "stack");
		}
	}
	g_key_file_set_comment(k, NULL, NULL,
			       " G4 Linux's Dock, left to right, as you've arranged it (the system's own is in\n"
			       " /usr/share/g4linux/shell/dock.conf). Folder= makes a folder in the Dock.", NULL);
	g_autofree char *f = settings_file("dock.conf"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_key_file_save_to_file(k, f, NULL);
}

static Stack *stack_new(Item *it, const char *spec, const char *sort, const char *display, const char *view)
{
	Stack *s = g_new0(Stack, 1);
	s->it = it;
	s->spec = g_strdup(spec);
	s->path = stack_resolve(spec);
	s->sort = !g_strcmp0(sort, "name") ? SORT_NAME : SORT_ADDED;
	s->display = !g_strcmp0(display, "fan") ? DISP_FAN : !g_strcmp0(display, "grid") ? DISP_GRID : DISP_AUTO;
	s->as_folder = !g_strcmp0(view, "folder");
	g_autoptr(GFile) f = g_file_new_for_path(s->path);
	s->mon = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (s->mon)
		g_signal_connect(s->mon, "changed", G_CALLBACK(stack_changed), s);
	it->stack = s;
	stack_compose(s);
	stack_load(s);
	return s;
}

/* Where the right-hand end of the Dock starts: its first folder, or the Trash. */
static guint right_start(void)
{
	for (guint i = 0; i < items->len; i++) {
		Item *it = items->pdata[i];
		if (it->stack || it->trash)
			return i;
	}
	return items->len;
}

/* A folder dropped onto the Dock's right-hand end, at `at` among the items. */
static void stack_add(const char *path, guint at)
{
	for (guint i = 0; i < items->len; i++) {
		Item *it = items->pdata[i];
		if (it->stack && !strcmp(it->stack->path, path))
			return;                  /* it's there already */
	}
	g_autofree char *base = g_filename_display_basename(path);
	g_autofree char *name = g_strdup(base);
	for (int n = 2; item_named(name); n++) {
		g_free(name);
		name = g_strdup_printf("%s %d", base, n);
	}
	Item *it = item_new(name, NULL, NULL, NULL, TRUE);
	/* Kept as ~/... when it's under home, so it goes where home goes. */
	const char *home = g_get_home_dir();
	g_autofree char *spec = g_str_has_prefix(path, home) && path[strlen(home)] == '/'
		? g_strconcat("~", path + strlen(home), NULL) : g_strdup(path);
	stack_new(it, spec, "added", "auto", "stack");
	g_ptr_array_insert(items, MIN(at, items->len), it);
	layout_dock();
	place_icons();
	dock_save();
}

/* ---- The right-click menu ---- */

static Item *menu_stack_item(GtkWidget *m) { return item_named(g_object_get_data(G_OBJECT(m), "stack")); }

static void on_stack_sort(GtkCheckMenuItem *m, gpointer v)
{
	Item *it = menu_stack_item(GTK_WIDGET(m));
	if (!it || !gtk_check_menu_item_get_active(m))
		return;
	it->stack->sort = GPOINTER_TO_INT(v);
	stack_load(it->stack);
	dock_save();
}
static void on_stack_display(GtkCheckMenuItem *m, gpointer v)
{
	Item *it = menu_stack_item(GTK_WIDGET(m));
	if (!it || !gtk_check_menu_item_get_active(m))
		return;
	it->stack->display = GPOINTER_TO_INT(v);
	dock_save();
}
static void on_stack_view(GtkCheckMenuItem *m, gpointer v)
{
	Item *it = menu_stack_item(GTK_WIDGET(m));
	if (!it || !gtk_check_menu_item_get_active(m))
		return;
	it->stack->as_folder = GPOINTER_TO_INT(v);
	stack_compose(it->stack);
	dock_save();
}
static void on_stack_open(GtkMenuItem *m, gpointer u)
{
	(void)u;
	Item *it = menu_stack_item(GTK_WIDGET(m));
	if (it)
		stack_open_folder(it->stack);
}
static void on_stack_remove(GtkMenuItem *m, gpointer u)
{
	(void)u;
	Item *it = menu_stack_item(GTK_WIDGET(m));
	if (!it)
		return;
	if (sp.s == it->stack)
		sp_close();
	g_ptr_array_remove(items, it);
	layout_dock();
	place_icons();
	dock_save();
}

static GtkWidget *stack_radio(GtkWidget *menu, GSList **g, const char *label, gboolean on, GCallback cb, int v, Item *it)
{
	GtkWidget *m = gtk_radio_menu_item_new_with_label(*g, label);
	*g = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(m));
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(m), on);
	g_object_set_data_full(G_OBJECT(m), "stack", g_strdup(it->name), g_free);
	g_signal_connect(m, "toggled", cb, GINT_TO_POINTER(v));
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	return m;
}

static GtkWidget *stack_submenu(GtkWidget *menu, const char *label)
{
	GtkWidget *sub = gtk_menu_new(), *m = menu_add(menu, label, NULL, NULL);
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(m), sub);
	return sub;
}

/* Its choices, as the Mac's: Sort by, Display as, View content as; Open; Remove. */
static void stack_menu(Item *it, GtkWidget *menu)
{
	Stack *s = it->stack;
	GSList *g = NULL;
	GtkWidget *sort = stack_submenu(menu, "Sort by");
	stack_radio(sort, &g, "Date Added", s->sort == SORT_ADDED, G_CALLBACK(on_stack_sort), SORT_ADDED, it);
	stack_radio(sort, &g, "Name", s->sort == SORT_NAME, G_CALLBACK(on_stack_sort), SORT_NAME, it);
	g = NULL;
	GtkWidget *disp = stack_submenu(menu, "Display as");
	stack_radio(disp, &g, "Fan", s->display == DISP_FAN, G_CALLBACK(on_stack_display), DISP_FAN, it);
	stack_radio(disp, &g, "Grid", s->display == DISP_GRID, G_CALLBACK(on_stack_display), DISP_GRID, it);
	stack_radio(disp, &g, "Automatic", s->display == DISP_AUTO, G_CALLBACK(on_stack_display), DISP_AUTO, it);
	g = NULL;
	GtkWidget *view = stack_submenu(menu, "View content as");
	stack_radio(view, &g, "Folder", s->as_folder, G_CALLBACK(on_stack_view), TRUE, it);
	stack_radio(view, &g, "Stack", !s->as_folder, G_CALLBACK(on_stack_view), FALSE, it);
	GtkWidget *subs[] = {sort, disp, view};
	for (int i = 0; i < 3; i++) {
		style_menu(subs[i]);
		gtk_menu_set_reserve_toggle_size(GTK_MENU(subs[i]), TRUE);
	}
	menu_line(menu);
	g_autofree char *base = g_filename_display_basename(s->path);
	g_autofree char *open = g_strdup_printf("Open “%s”", base);
	GtkWidget *m = menu_add(menu, open, G_CALLBACK(on_stack_open), NULL);
	g_object_set_data_full(G_OBJECT(m), "stack", g_strdup(it->name), g_free);
	m = menu_add(menu, "Remove from Dock", G_CALLBACK(on_stack_remove), NULL);
	g_object_set_data_full(G_OBJECT(m), "stack", g_strdup(it->name), g_free);
}

/* ---- Dragged onto the Dock ----
 *
 * As the Mac's: while something is dragged over the Dock it magnifies along the pointer
 * (dock_follow, the same kept icon sizes as for the pointer), and the icon under it
 * darkens (drop_hi) if it will take what's dragged:
 *   the Trash     files go into it, a disk dropped there is ejected;
 *   a folder      the files go into it: moved on the same disk, copied from another, as
 *                 Finder does (gio move or copy, so the Dock never waits for it);
 *   a program     one that opens every one of them (its launcher's MimeType): dropped,
 *                 it opens them.
 * Others don't, and take nothing. A folder dragged between the folders on the right
 * stays in the Dock (a gap-marker shows where). What's dragged is asked for once, as the
 * drag first comes over the Dock, to know what it is. */

static int drop_at = -1;             /* where a dragged folder would go, among the items; -1 none */
enum { DROP_NONE, DROP_TRASH, DROP_FOLDER, DROP_APP, DROP_KEEP };

static struct {
	GdkDragContext *ctx;             /* the drag these are for */
	char **uris, **types;            /* what's dragged; its content types */
	gboolean asked, any_dir;
	int x;                           /* the pointer at the last drag-motion (an answer's own x is 0) */
} dg;

static GHashTable *drop_apps;        /* program -> its launcher (GDesktopAppInfo), or none */
static gint64 drop_apps_at;

/* Where along the Dock a drop at bar position bx goes, if it's the right-hand end
 * (by the icons as they're drawn, magnified or not). */
static int drop_index(double bx)
{
	guint first = right_start(), n = items->len;
	if (first >= n)
		return -1;
	double x[n], size[n], l, r;
	dock_geometry(x, size, &l, &r);
	/* From the middle of the last icon before the rule, to the Trash (not on it: that's
	 * for putting things in it). */
	if (bx < x[first] - 9 - size[first] / 2.0)
		return -1;
	guint at = first;
	for (guint i = first; i < n; i++) {
		Item *it = items->pdata[i];
		if (it->trash) {
			if (bx >= x[i] + size[i] / 4.0)
				return -1;
			break;
		}
		if (bx > x[i] + size[i] / 2.0)
			at = i + 1;
	}
	return at;
}

/* A program's launcher, from its command: every launcher read once (and again a minute
 * later, for programs installed since), the drag's first time over a program. */
static GDesktopAppInfo *drop_app_for(Item *it)
{
	if (!it->cmd)
		return NULL;
	gint64 now = g_get_monotonic_time();
	if (!drop_apps || now - drop_apps_at > 60 * G_USEC_PER_SEC) {
		if (drop_apps)
			g_hash_table_destroy(drop_apps);
		drop_apps = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
		drop_apps_at = now;
		GList *all = g_app_info_get_all();
		for (GList *l = all; l; l = l->next) {
			if (!G_IS_DESKTOP_APP_INFO(l->data) || !g_desktop_app_info_get_string(l->data, "MimeType"))
				continue;
			g_autofree char *prog = program_of(g_app_info_get_commandline(l->data));
			if (prog && !g_hash_table_contains(drop_apps, prog))
				g_hash_table_insert(drop_apps, g_steal_pointer(&prog), g_object_ref(l->data));
		}
		g_list_free_full(all, g_object_unref);
	}
	g_autofree char *prog = program_of(it->cmd);
	return prog ? g_hash_table_lookup(drop_apps, prog) : NULL;
}

/* Does the program open every one of what's dragged? */
static gboolean drop_app_takes(GDesktopAppInfo *info)
{
	if (!info || !dg.types || !*dg.types)
		return FALSE;
	g_autofree char *mt = g_desktop_app_info_get_string(info, "MimeType");
	g_auto(GStrv) can = g_strsplit(mt ? mt : "", ";", -1);
	for (char **t = dg.types; *t; t++) {
		gboolean ok = FALSE;
		for (char **c = can; *c && !ok; c++)
			ok = **c && g_content_type_is_a(*t, *c);
		if (!ok)
			return FALSE;
	}
	return TRUE;
}

/* What a drop at x would do, on which item. */
static int drop_kind(int x, int *on)
{
	int i = item_at(x);
	*on = i;
	Item *it = i >= 0 ? items->pdata[i] : NULL;
	if (it && it->trash)
		return dg.uris ? DROP_TRASH : DROP_NONE;
	if (it && dg.uris) {
		/* On an icon: into it. (But a folder dragged to the right-hand end goes between
		 * the icons there from their edges: into one only from its middle.) */
		guint n = items->len;
		double xs[n], size[n], l, r, bx = x - dock_bx;
		dock_geometry(xs, size, &l, &r);
		gboolean between = dg.any_dir && (guint)i >= right_start();
		gboolean middle = !between || (bx > xs[i] + size[i] * .15 && bx < xs[i] + size[i] * .85);
		if (middle && it->stack)
			return DROP_FOLDER;
		if (middle && !it->stack && drop_app_takes(drop_app_for(it)))
			return DROP_APP;
	}
	*on = -1;
	return dg.any_dir && drop_index(x - dock_bx) >= 0 ? DROP_KEEP : DROP_NONE;
}

/* On the same disk as the folder (a move), or not (a copy)? */
static gboolean drop_same_disk(const char *folder)
{
	g_autofree char *first = dg.uris && *dg.uris ? g_filename_from_uri(dg.uris[0], NULL, NULL) : NULL;
	GStatBuf a, b;
	return first && g_stat(first, &a) == 0 && g_stat(folder, &b) == 0 && a.st_dev == b.st_dev;
}

/* Shown as it would be: the icon darkened, or the gap-marker; and the drag told. */
static void drop_show(GdkDragContext *c, int x, guint t)
{
	int on, kind = drop_kind(x, &on);
	int at = kind == DROP_KEEP ? drop_index(x - dock_bx) : -1;
	if (on != drop_hi || at != drop_at) {
		drop_hi = on;
		drop_at = at;
		gtk_widget_queue_draw(dock);
		if (hardware_test) {
			static const char *const say[] = {"nothing", "the Trash", "into a folder", "opened with it", "kept in the Dock"};
			g_printerr("dock: a drop would be %s%s%s\n", say[kind], on >= 0 ? ": " : "",
				   on >= 0 ? ((Item *)items->pdata[on])->name : "");
		}
	}
	GdkDragAction can = gdk_drag_context_get_actions(c), act = 0;
	if (kind == DROP_TRASH)
		act = can & GDK_ACTION_MOVE ? GDK_ACTION_MOVE : GDK_ACTION_COPY;
	else if (kind == DROP_FOLDER)
		act = can & GDK_ACTION_MOVE && drop_same_disk(((Item *)items->pdata[on])->stack->path) ? GDK_ACTION_MOVE
												     : GDK_ACTION_COPY;
	else if (kind == DROP_APP)
		act = GDK_ACTION_COPY;
	else if (kind == DROP_KEEP)
		act = GDK_ACTION_LINK;
	gdk_drag_status(c, act, t);
}

static void drop_forget(void)
{
	g_clear_pointer(&dg.uris, g_strfreev);
	g_clear_pointer(&dg.types, g_strfreev);
	dg.asked = dg.any_dir = FALSE;
	dg.ctx = NULL;
}

static gboolean on_dock_drag_motion(GtkWidget *w, GdkDragContext *c, int x, int y, guint t, gpointer u)
{
	(void)y; (void)u;
	if (dg.ctx != c) {
		drop_forget();
		dg.ctx = c;
	}
	dock_follow(x);
	dg.x = x;
	if (!dg.asked) {
		/* What is it? Asked once: the answer comes to on_dock_drag_data. */
		dg.asked = TRUE;
		gtk_drag_get_data(w, c, gdk_atom_intern_static_string("text/uri-list"), t);
		gdk_drag_status(c, 0, t);
		return TRUE;
	}
	drop_show(c, x, t);
	return TRUE;
}

static void on_dock_drag_leave(GtkWidget *w, GdkDragContext *c, guint t, gpointer u)
{
	/* (Before a drop too: what's dragged is kept for it, until another drag.) */
	(void)w; (void)c; (void)t; (void)u;
	if (hardware_test)
		g_printerr("dock: the drag left\n");
	drop_at = drop_hi = -1;
	dock_unfollow();
	gtk_widget_queue_draw(dock);
}

static gboolean drop_do(GdkDragContext *c, int x, guint t);

static gboolean on_dock_drag_drop(GtkWidget *w, GdkDragContext *c, int x, int y, guint t, gpointer u)
{
	(void)y; (void)u;
	if (hardware_test)
		g_printerr("dock: dropped at %d (%s)\n", x, dg.ctx == c && dg.uris ? "known" : "asking");
	if (dg.ctx != c || !dg.uris) {
		/* Not known yet (dropped at once): asked now, done when it comes. */
		drop_forget();
		dg.ctx = c;
		dg.asked = TRUE;
		dg.x = -1;
		g_object_set_data(G_OBJECT(c), "g4-dropping", GINT_TO_POINTER(x + 1));
		gtk_drag_get_data(w, c, gdk_atom_intern_static_string("text/uri-list"), t);
		return TRUE;
	}
	return drop_do(c, x, t);
}

static gboolean drop_do(GdkDragContext *c, int x, guint t)
{
	int on, kind = drop_kind(x, &on);
	Item *it = on >= 0 ? items->pdata[on] : NULL;
	gboolean done = FALSE;
	if (kind == DROP_TRASH) {
		for (char **uri = dg.uris; uri && *uri; uri++) {
			g_autoptr(GFile) f = g_file_new_for_uri(*uri);
			g_autoptr(GMount) m = g_file_find_enclosing_mount(f, NULL, NULL);
			g_autoptr(GFile) root = m ? g_mount_get_root(m) : NULL;
			if (root && g_file_equal(root, f) && (g_mount_can_eject(m) || g_mount_can_unmount(m))) {
				if (g_mount_can_eject(m))      /* a disk: ejected */
					g_mount_eject_with_operation(m, G_MOUNT_UNMOUNT_NONE, NULL, NULL, NULL, NULL);
				else
					g_mount_unmount_with_operation(m, G_MOUNT_UNMOUNT_NONE, NULL, NULL, NULL, NULL);
				done = TRUE;
			} else
				done |= g_file_trash(f, NULL, NULL);
		}
		update_trash();
	} else if (kind == DROP_FOLDER) {
		/* gio move/copy URI... FOLDER, left to run: the Dock doesn't wait for it. */
		g_autoptr(GPtrArray) argv = g_ptr_array_new();
		g_ptr_array_add(argv, "gio");
		g_ptr_array_add(argv, drop_same_disk(it->stack->path) ? "move" : "copy");
		g_ptr_array_add(argv, "--");
		for (char **uri = dg.uris; *uri; uri++)
			g_ptr_array_add(argv, *uri);
		g_ptr_array_add(argv, it->stack->path);
		g_ptr_array_add(argv, NULL);
		done = g_spawn_async(NULL, (char **)argv->pdata, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL, NULL,
				     NULL, NULL, NULL);
	} else if (kind == DROP_APP) {
		GList *l = NULL;
		for (char **uri = dg.uris; *uri; uri++)
			l = g_list_append(l, *uri);
		done = g_app_info_launch_uris(G_APP_INFO(drop_app_for(it)), l, NULL, NULL);
		g_list_free(l);
		if (done && !it->wins->len) {
			it->hop = 54;                   /* (its launch hop, as launch()'s) */
			g_timeout_add(33, hop, NULL);
		}
	} else if (kind == DROP_KEEP) {
		int at = drop_index(x - dock_bx);
		for (char **uri = dg.uris; at >= 0 && *uri; uri++) {
			g_autofree char *path = g_filename_from_uri(*uri, NULL, NULL);
			if (path && g_file_test(path, G_FILE_TEST_IS_DIR)) {
				stack_add(path, at++);
				done = TRUE;
			}
		}
	}
	if (hardware_test)
		g_printerr("dock: dropped (%d) on %s: %s\n", kind, it && it->name ? it->name : "nothing", done ? "done" : "not done");
	/* (Moved by us, if moved: the program it came from deletes nothing.) */
	gtk_drag_finish(c, done, FALSE, t);
	drop_forget();
	drop_at = drop_hi = -1;
	gtk_widget_queue_draw(dock);
	return done;
}

static void on_dock_drag_data(GtkWidget *w, GdkDragContext *c, int x, int y, GtkSelectionData *d, guint info, guint t, gpointer u)
{
	(void)w; (void)x; (void)y; (void)info; (void)u;   /* (x and y: only a drop's are given) */
	if (c != dg.ctx)
		return;
	g_clear_pointer(&dg.uris, g_strfreev);
	g_clear_pointer(&dg.types, g_strfreev);
	dg.uris = gtk_selection_data_get_uris(d);
	if (!dg.uris)
		dg.uris = g_new0(char *, 1);
	/* Their kinds, from their names (no reading them): a folder's is inode/directory. */
	guint n = g_strv_length(dg.uris);
	dg.types = g_new0(char *, MIN(n, 64) + 1);
	for (guint i = 0; i < n && i < 64; i++) {
		g_autofree char *path = g_filename_from_uri(dg.uris[i], NULL, NULL);
		g_autofree char *name = g_path_get_basename(path ? path : dg.uris[i]);
		gboolean dir = path && g_file_test(path, G_FILE_TEST_IS_DIR);
		dg.any_dir |= dir;
		dg.types[i] = dir ? g_strdup("inode/directory") : g_content_type_guess(name, NULL, 0, NULL);
	}
	int dropping = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), "g4-dropping"));
	if (dropping) {
		drop_do(c, dropping - 1, t);
		return;
	}
	drop_show(c, dg.x, t);           /* (where the pointer is: GTK gives x only for a drop) */
}

static void stacks_accept_drops(void)
{
	static GtkTargetEntry uris = {"text/uri-list", 0, 0};
	gtk_drag_dest_set(dock, 0, &uris, 1, GDK_ACTION_LINK | GDK_ACTION_COPY | GDK_ACTION_MOVE);
	g_signal_connect(dock, "drag-motion", G_CALLBACK(on_dock_drag_motion), NULL);
	g_signal_connect(dock, "drag-leave", G_CALLBACK(on_dock_drag_leave), NULL);
	g_signal_connect(dock, "drag-drop", G_CALLBACK(on_dock_drag_drop), NULL);
	g_signal_connect(dock, "drag-data-received", G_CALLBACK(on_dock_drag_data), NULL);
}

/* Where a dropped folder would go: a bright gap-marker between the icons. */
static void stacks_draw_drop(cairo_t *cr, double *x, double *size)
{
	if (drop_at < 0)
		return;
	guint n = items->len;
	double at = (guint)drop_at < n ? x[drop_at] - GAP / 2.0 - 1 : x[n - 1] + size[n - 1] + 1;
	rounded(cr, at - 1.5, 6, 3, DOCK_H - 12, 1.5);
	cairo_set_source_rgba(cr, 1, 1, 1, .9);
	cairo_fill(cr);
}
